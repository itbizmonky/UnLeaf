// UnLeaf - IPC Server Implementation

#include "ipc_server.h"
#include "pipe_io.h"
#include "engine_core.h"
#include "../common/logger.h"
#include "../common/win_string_utils.h"
#include <algorithm>
#include <sstream>
#include <nlohmann/json.hpp>

namespace unleaf {

IPCServer& IPCServer::Instance() {
    static IPCServer instance;
    return instance;
}

IPCServer::IPCServer()
    : running_(false)
    , stopRequested_(false)
    , stopEvent_(nullptr) {
}

IPCServer::~IPCServer() {
    Stop();
}

bool IPCServer::Initialize() {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) {
        LOG_ERROR(L"IPC: Failed to create stop event");
        return false;
    }

    LOG_INFO(L"IPC: Initialized");
    return true;
}

void IPCServer::Start() {
    if (running_.load()) return;

    running_ = true;
    stopRequested_ = false;
    ResetEvent(stopEvent_);

    serverThread_ = std::thread(&IPCServer::ServerLoop, this);
    LOG_INFO(L"IPC: Server started");
}

void IPCServer::Stop() {
    if (!running_.load()) return;

    stopRequested_ = true;
    SetEvent(stopEvent_);

    if (serverThread_.joinable()) {
        serverThread_.join();
    }

    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }

    running_ = false;
    LOG_INFO(L"IPC: Server stopped");
}

void IPCServer::SetCommandHandler(IPCCommand cmd, CommandHandler handler) {
    CSLockGuard lock(handlerCs_);
    handlers_[cmd] = std::move(handler);
}

void IPCServer::ServerLoop() {
    LOG_INFO(L"IPC: Server loop started (secured)");

    // Create security descriptor - REQUIRED for security
    PipeSecurityDescriptor pipeSecurity;
    if (!pipeSecurity.Initialize()) {
        // Do NOT continue without DACL - security risk
        LOG_ERROR(L"IPC: DACL initialization failed - IPC disabled");
        return;
    }
    LOG_INFO(L"IPC: Security descriptor initialized (SYSTEM + Admins only)");

    int consecutiveFailures = 0;
    bool createAlerted = false;   // an ALERT for the failing first instance was logged
    const DWORD bufferSize = static_cast<DWORD>(UNLEAF_MAX_IPC_DATA_SIZE);
    auto createInstance = [&pipeSecurity, bufferSize](bool first) {
        return pipe_io::CreatePipeInstance(PIPE_NAME, first, pipeSecurity.GetSecurityAttributes(),
                                           bufferSize);
    };

    // The instance made ready for the next client while one is being served. While it exists the
    // name is held by this process, and a client that sends two requests back to back (one
    // connection each) finds it at once.
    HANDLE next = INVALID_HANDLE_VALUE;

    while (!stopRequested_.load()) {
        HANDLE pipeHandle = next;
        next = INVALID_HANDLE_VALUE;
        if (pipeHandle == INVALID_HANDLE_VALUE) {
            // No instance is held here: the first one must not find the name already in use
            // (FILE_FLAG_FIRST_PIPE_INSTANCE). It is never made without the flag.
            pipeHandle = createInstance(/*first=*/true);
            if (pipeHandle == INVALID_HANDLE_VALUE) {
                const DWORD err = GetLastError();
                consecutiveFailures++;
                if (err == ERROR_ACCESS_DENIED && !createAlerted) {
                    LOG_ALERT(L"IPC: the pipe name is already in use by another process - retrying");
                    createAlerted = true;
                }
                if (consecutiveFailures == 10) {
                    LOG_ERROR(L"IPC: CreateNamedPipe failed 10 consecutive times (error " +
                              std::to_wstring(err) + L")");
                }
                const DWORD backoff = static_cast<DWORD>(
                    std::min(1000 * (1 << std::min(consecutiveFailures - 1, 4)), 30000));
                // The back-off ends early when the service stops
                if (WaitForSingleObject(stopEvent_, backoff) == WAIT_OBJECT_0) break;
                continue;
            }
            if (createAlerted) {
                LOG_INFO(L"IPC: the pipe is available again");
                createAlerted = false;
            }
        }

        consecutiveFailures = 0;

        // Check stop flag before waiting for connection
        if (stopRequested_.load()) {
            CloseHandle(pipeHandle);
            break;
        }

        // Wait for a client (or the stop event: the wait is cancelled and finished first)
        const pipe_io::IoResult connected = pipe_io::ConnectPipe(pipeHandle, INFINITE, stopEvent_);
        if (connected == pipe_io::IoResult::Stopped) {
            CloseHandle(pipeHandle);
            break;
        }
        if (connected != pipe_io::IoResult::Done) {
            CloseHandle(pipeHandle);   // e.g. the client went away before it was served
            continue;
        }

        // Make the next instance before serving this client (at most two instances: this one
        // and the waiting one)
        next = createInstance(/*first=*/false);

        // Handle client in this thread (simple approach)
        HandleClient(pipeHandle);

        // Still no next instance: try once more while this one keeps the name. If it cannot be
        // made, the next round makes the first instance again.
        if (next == INVALID_HANDLE_VALUE) next = createInstance(/*first=*/false);
        CloseHandle(pipeHandle);
    }

    if (next != INVALID_HANDLE_VALUE) CloseHandle(next);

    LOG_INFO(L"IPC: Server loop ended");
}

void IPCServer::HandleClient(HANDLE pipeHandle) {
    // Read message header (5-second limit; the wait ends with nothing pending)
    IPCMessage header;
    if (pipe_io::ReadPipe(pipeHandle, &header, sizeof(header), kIoTimeoutMs, stopEvent_) !=
        pipe_io::IoResult::Done) {
        return;
    }

    // Authorization check before processing command
    AuthResult auth = AuthorizeClient(pipeHandle, header.command);
    if (auth != AuthResult::AUTHORIZED) {
        LOG_ALERT(L"IPC: Unauthorized command attempt cmd=" +
                  std::to_wstring(static_cast<uint32_t>(header.command)) +
                  L" auth=" + std::to_wstring(static_cast<int>(auth)));
        SendResponse(pipeHandle, IPCResponse::RESP_ERROR_ACCESS_DENIED,
                     "{\"error\": \"Access denied\"}");
        return;
    }

    // Read message data (with size validation)
    std::string data;
    if (header.dataLength > 0) {
        if (header.dataLength >= UNLEAF_MAX_IPC_DATA_SIZE) {
            SendResponse(pipeHandle, IPCResponse::RESP_ERROR_INVALID_INPUT,
                         R"({"error": "Data too large"})");
            return;
        }
        data.resize(header.dataLength);
        if (pipe_io::ReadPipe(pipeHandle, &data[0], header.dataLength, kIoTimeoutMs, stopEvent_) !=
            pipe_io::IoResult::Done) {
            return;
        }
    }

    // Process command
    std::string responseData = ProcessCommand(header.command, data);

    // Send response
    SendResponse(pipeHandle, IPCResponse::RESP_SUCCESS, responseData);
}

CommandPermission IPCServer::GetCommandPermission(IPCCommand cmd) {
    switch (cmd) {
        case IPCCommand::CMD_GET_STATUS:
        case IPCCommand::CMD_GET_LOGS:
        case IPCCommand::CMD_GET_STATS:
        case IPCCommand::CMD_GET_CONFIG:
        case IPCCommand::CMD_HEALTH_CHECK:
            return CommandPermission::PUBLIC;

        case IPCCommand::CMD_ADD_TARGET:
        case IPCCommand::CMD_REMOVE_TARGET:
        case IPCCommand::CMD_SET_INTERVAL:
            return CommandPermission::ADMIN;

        case IPCCommand::CMD_STOP_SERVICE:
            return CommandPermission::SYSTEM_ONLY;

        default:
            return CommandPermission::SYSTEM_ONLY;  // Unknown commands require highest privilege
    }
}

AuthResult IPCServer::AuthorizeClient(HANDLE pipeHandle, IPCCommand cmd) {
    CommandPermission required = GetCommandPermission(cmd);

    // PUBLIC commands are always allowed
    if (required == CommandPermission::PUBLIC) {
        return AuthResult::AUTHORIZED;
    }

    // Impersonate the client to check their credentials
    if (!ImpersonateNamedPipeClient(pipeHandle)) {
        return AuthResult::ERROR_IMPERSONATION;
    }

    // Get the thread token (impersonated). Opened with this process's rights (OpenAsSelf): the
    // client may allow only the identification level, which is enough to read its groups.
    HANDLE hToken = nullptr;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &hToken)) {
        RevertToSelf();
        return AuthResult::ERROR_TOKEN;
    }

    bool authorized = false;

    if (required == CommandPermission::SYSTEM_ONLY) {
        // SYSTEM_ONLY: Allow SYSTEM account OR elevated administrators
        authorized = IsTokenSystem(hToken) || IsTokenAdmin(hToken);
    } else if (required == CommandPermission::ADMIN) {
        // ADMIN: Require administrator group membership
        authorized = IsTokenAdmin(hToken);
    }

    CloseHandle(hToken);
    RevertToSelf();

    return authorized ? AuthResult::AUTHORIZED : AuthResult::UNAUTHORIZED;
}

static const char* GetModeString(OperationMode mode) {
    switch (mode) {
        case OperationMode::NORMAL: return "NORMAL";
        case OperationMode::DEGRADED_ETW: return "DEGRADED_ETW";
        default: return "UNKNOWN";
    }
}

std::string IPCServer::ProcessCommand(IPCCommand cmd, const std::string& data) {
    CSLockGuard lock(handlerCs_);

    // Input validation BEFORE handler dispatch
    switch (cmd) {
        case IPCCommand::CMD_ADD_TARGET:
        case IPCCommand::CMD_REMOVE_TARGET: {
            if (data.empty()) {
                LOG_ALERT(L"IPC: Validation failed - empty process name");
                return "{\"error\": \"Process name required\"}";
            }
            std::wstring processName = unleaf::Utf8ToWide(data.c_str());
            if (!IsValidTargetEntry(processName)) {
                LOG_ALERT(L"IPC: Validation failed - invalid process name '" + processName + L"'");
                return "{\"error\": \"Invalid process name\"}";
            }
            // Validation passed - call handler
            auto it = handlers_.find(cmd);
            if (it != handlers_.end() && it->second) {
                return it->second(data);
            }
            return R"({"error": "Handler not registered"})";
        }

        case IPCCommand::CMD_SET_INTERVAL: {
            if (data.size() != sizeof(uint32_t)) {
                LOG_ALERT(L"IPC: Validation failed - invalid interval format");
                return R"({"error": "Invalid interval format"})";
            }
            uint32_t interval = 0;
            memcpy(&interval, data.data(), sizeof(uint32_t));
            if (interval < UNLEAF_MIN_INTERVAL_MS || interval > UNLEAF_MAX_INTERVAL_MS) {
                LOG_ALERT(L"IPC: Validation failed - interval " + std::to_wstring(interval) +
                          L" out of range (10-60000ms)");
                return "{\"error\": \"Interval out of range (10-60000ms)\"}";
            }
            // Validation passed - call handler
            auto it = handlers_.find(cmd);
            if (it != handlers_.end() && it->second) {
                return it->second(data);
            }
            return R"({"error": "Handler not registered"})";
        }

        default:
            break;
    }

    // Check for registered handler (other commands)
    auto it = handlers_.find(cmd);
    if (it != handlers_.end() && it->second) {
        return it->second(data);
    }

    // Default handlers
    switch (cmd) {
        case IPCCommand::CMD_GET_STATUS: {
            return engine_logic::FormatStatusJson(WideToUtf8(VERSION));
        }
        case IPCCommand::CMD_STOP_SERVICE: {
            // Signal stop (handled by service main)
            return "{\"result\": \"stopping\"}";
        }
        case IPCCommand::CMD_GET_LOGS: {
            // Parse offset from request data
            uint64_t clientOffset = 0;
            if (data.size() >= sizeof(LogRequest)) {
                const LogRequest* req = reinterpret_cast<const LogRequest*>(data.data());
                clientOffset = req->offset;
            }
            return GetLogsFromOffset(clientOffset);
        }
        case IPCCommand::CMD_GET_STATS: {
            // Return the current number of tracked processes as a 4-byte binary
            uint32_t count = static_cast<uint32_t>(EngineCore::Instance().GetActiveProcessCount());
            return std::string(reinterpret_cast<const char*>(&count), sizeof(uint32_t));
        }
        case IPCCommand::CMD_HEALTH_CHECK: {
            // Health check API (nlohmann/json)
            auto health = EngineCore::Instance().GetHealthInfo();

            // Determine overall status
            const char* status = "healthy";
            if (!health.engineRunning) {
                status = "unhealthy";
            } else if (!health.etwHealthy || health.mode != OperationMode::NORMAL) {
                status = "degraded";
            }

            // Build active_processes JSON array
            nlohmann::json activeProcs = nlohmann::json::array();
            for (const auto& p : health.activeProcessDetails) {
                activeProcs.push_back({
                    {"pid", p.pid},
                    {"name", unleaf::WideToUtf8(p.name.c_str())},
                    {"phase", p.phase},
                    {"violations", p.violations},
                    {"is_child", p.isChild}
                });
            }

            nlohmann::json j;
            j["schema_version"] = 1;
            j["status"] = status;
            j["uptime_seconds"] = health.uptimeMs / 1000;

            j["engine"] = {
                {"running", health.engineRunning},
                {"mode", GetModeString(health.mode)},
                {"active_processes", activeProcs},
                {"total_violations", health.totalViolations},
                {"phases", {
                    {"aggressive", health.aggressiveCount},
                    {"stable", health.stableCount},
                    {"persistent", health.persistentCount}
                }}
            };

            j["etw"] = {
                {"healthy", health.etwHealthy},
                {"event_count", health.etwEventCount}
            };

            j["wakeups"] = {
                {"config_change", health.wakeupConfigChange},
                {"safety_net", health.wakeupSafetyNet},
                {"enforcement_request", health.wakeupEnforcementRequest},
                {"process_exit", health.wakeupProcessExit}
            };

            j["enforcement"] = {
                {"persistent_applied", health.persistentEnforceApplied},
                {"persistent_skipped", health.persistentEnforceSkipped},
                {"total", health.totalEnforcements},
                {"success", health.enforceSuccessCount},
                {"fail", health.enforceFailCount},
                {"avg_latency_us", health.enforceLatencyAvgUs},
                {"max_latency_us", health.enforceLatencyMaxUs},
                {"etw_thread_deduped", health.etwThreadDeduped},
                {"last_enforce_time_ms", health.lastEnforceTimeMs}
            };

            j["errors"] = {
                {"access_denied", health.error5Count},
                {"invalid_parameter", health.error87Count},
                {"shutdown_warnings", health.shutdownWarnings}
            };

            j["config"] = {
                {"changes_detected", health.configChangeDetected},
                {"reloads", health.configReloadCount}
            };

            j["ipc"] = {{"healthy", true}};

            try {
                return j.dump();
            } catch (const std::exception& e) {
                LOG_ERROR(std::wstring(L"[EXC] CMD_HEALTH_CHECK JSON: ") +
                          unleaf::Utf8ToWide(e.what()));
                return R"({"schema_version":1,"status":"error","error":"JSON serialization failed"})";
            } catch (...) {
                LOG_ERROR(L"[EXC] CMD_HEALTH_CHECK JSON: unknown exception");
                return R"({"schema_version":1,"status":"error","error":"JSON serialization failed"})";
            }
        }
        default:
            return R"({"error": "Unknown command"})";
    }
}

std::string IPCServer::GetLogsFromOffset(uint64_t clientOffset) {
    const std::wstring& logPath = LightweightLogger::Instance().GetLogPath();

    // Prepare empty response header
    LogResponseHeader header = { 0, 0 };

    if (logPath.empty()) {
        std::string result(sizeof(header), '\0');
        memcpy(&result[0], &header, sizeof(header));
        return result;
    }

    // Open log file for reading.
    // FILE_SHARE_DELETE is required so that Logger rotation (MoveFileExW) is not
    // blocked while this transient read handle is open.
    HANDLE hFile = CreateFileW(
        logPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );

    if (hFile == INVALID_HANDLE_VALUE) {
        std::string result(sizeof(header), '\0');
        memcpy(&result[0], &header, sizeof(header));
        return result;
    }

    // Get file size
    LARGE_INTEGER fileSize;
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart == 0) {
        CloseHandle(hFile);
        std::string result(sizeof(header), '\0');
        memcpy(&result[0], &header, sizeof(header));
        return result;
    }

    uint64_t currentSize = static_cast<uint64_t>(fileSize.QuadPart);

    // If file was truncated (rotated), reset offset
    if (clientOffset > currentSize) {
        clientOffset = 0;
    }

    // If no new data, return header only
    if (clientOffset >= currentSize) {
        header.newOffset = currentSize;
        header.dataLength = 0;
        CloseHandle(hFile);
        std::string result(sizeof(header), '\0');
        memcpy(&result[0], &header, sizeof(header));
        return result;
    }

    const uint64_t maxRead = UNLEAF_MAX_LOG_READ_SIZE;
    uint64_t available = currentSize - clientOffset;
    uint64_t toRead = (available > maxRead) ? maxRead : available;

    // Seek to client's offset
    LARGE_INTEGER li;
    li.QuadPart = static_cast<LONGLONG>(clientOffset);
    SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN);

    // Read data
    std::string logData(static_cast<size_t>(toRead), '\0');
    DWORD bytesRead = 0;
    if (!ReadFile(hFile, &logData[0], static_cast<DWORD>(toRead), &bytesRead, nullptr)) {
        CloseHandle(hFile);
        std::string result(sizeof(header), '\0');
        memcpy(&result[0], &header, sizeof(header));
        return result;
    }

    CloseHandle(hFile);
    logData.resize(bytesRead);

    // Set new offset
    header.newOffset = clientOffset + bytesRead;
    header.dataLength = bytesRead;

    // Build response: header + log data
    std::string result(sizeof(header) + logData.size(), '\0');
    memcpy(&result[0], &header, sizeof(header));
    if (!logData.empty()) {
        memcpy(&result[sizeof(header)], logData.data(), logData.size());
    }

    return result;
}

bool IPCServer::SendResponse(HANDLE pipe, IPCResponse response, const std::string& data) {
    IPCResponseMessage header;
    header.response = response;
    header.dataLength = static_cast<uint32_t>(data.size());

    // Two messages (the header, then the data), each within the time limit. A client that does
    // not read is left after the limit (or at once when the service stops). No flush: the client
    // reads what was written even after this side closes the instance.
    if (pipe_io::WritePipe(pipe, &header, sizeof(header), kIoTimeoutMs, stopEvent_) !=
        pipe_io::IoResult::Done) {
        return false;
    }
    if (!data.empty() &&
        pipe_io::WritePipe(pipe, data.data(), static_cast<DWORD>(data.size()), kIoTimeoutMs, stopEvent_) !=
        pipe_io::IoResult::Done) {
        return false;
    }
    return true;
}

} // namespace unleaf
