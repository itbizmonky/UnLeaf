// UnLeaf - IPC Server Implementation

#include "ipc_server.h"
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

    // One pipe instance (overlapped I/O, the DACL above)
    auto createInstance = [&pipeSecurity]() {
        return CreateNamedPipeW(
            PIPE_NAME,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            static_cast<DWORD>(UNLEAF_MAX_IPC_DATA_SIZE),   // Output buffer size
            static_cast<DWORD>(UNLEAF_MAX_IPC_DATA_SIZE),   // Input buffer size
            0,      // Default timeout
            pipeSecurity.GetSecurityAttributes()
        );
    };

    // The instance made ready for the next client while one is being served. A client that
    // sends two requests back to back (one connection each) finds it at once; without it, the
    // second connection fails while this loop closes the served instance and makes a new one.
    HANDLE next = INVALID_HANDLE_VALUE;

    while (!stopRequested_.load()) {
        HANDLE pipeHandle = next;
        next = INVALID_HANDLE_VALUE;
        if (pipeHandle == INVALID_HANDLE_VALUE) pipeHandle = createInstance();

        if (pipeHandle == INVALID_HANDLE_VALUE) {
            consecutiveFailures++;
            if (consecutiveFailures == 10) {
                LOG_ERROR(L"IPC: CreateNamedPipe failed 10 consecutive times");
            }
            DWORD backoff = std::min(1000 * (1 << std::min(consecutiveFailures - 1, 4)), 30000);
            Sleep(backoff);
            continue;
        }

        consecutiveFailures = 0;

        // Check stop flag before waiting for connection
        if (stopRequested_.load()) {
            CloseHandle(pipeHandle);
            break;
        }

        // Wait for client connection (with stop check using overlapped I/O)
        OVERLAPPED overlapped = {};
        overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!overlapped.hEvent) {
            CloseHandle(pipeHandle);
            continue;
        }

        BOOL connected = ConnectNamedPipe(pipeHandle, &overlapped);
        DWORD lastError = GetLastError();

        if (!connected && lastError == ERROR_IO_PENDING) {
            // Wait for connection or stop event
            HANDLE waitHandles[] = { overlapped.hEvent, stopEvent_ };
            DWORD waitResult = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);

            if (waitResult == WAIT_OBJECT_0 + 1) {
                // Stop requested
                CancelIo(pipeHandle);
                CloseHandle(overlapped.hEvent);
                CloseHandle(pipeHandle);
                break;
            }

            // Check if connection succeeded
            DWORD bytesTransferred;
            if (!GetOverlappedResult(pipeHandle, &overlapped, &bytesTransferred, FALSE)) {
                CloseHandle(overlapped.hEvent);
                CloseHandle(pipeHandle);
                continue;
            }
        }
        else if (!connected && lastError != ERROR_PIPE_CONNECTED) {
            CloseHandle(overlapped.hEvent);
            CloseHandle(pipeHandle);
            continue;
        }

        CloseHandle(overlapped.hEvent);

        // Make the next instance before serving this client (at most two instances: this one
        // and the waiting one). If it cannot be made, the next round makes one as before.
        next = createInstance();

        // Handle client in this thread (simple approach)
        // For high-concurrency, use thread pool
        HandleClient(pipeHandle);
        CloseHandle(pipeHandle);
    }

    if (next != INVALID_HANDLE_VALUE) CloseHandle(next);

    LOG_INFO(L"IPC: Server loop ended");
}

void IPCServer::HandleClient(HANDLE pipeHandle) {
    // Read message header (Overlapped I/O with 5-second timeout)
    IPCMessage header;
    DWORD bytesRead = 0;

    OVERLAPPED ov = {};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return;

    BOOL ok = ReadFile(pipeHandle, &header, sizeof(header), nullptr, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        HANDLE waits[] = { ov.hEvent, stopEvent_ };
        DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 5000);
        if (wr != WAIT_OBJECT_0) {
            CancelIo(pipeHandle);
            CloseHandle(ov.hEvent);
            return;
        }
        if (!GetOverlappedResult(pipeHandle, &ov, &bytesRead, FALSE)) {
            CloseHandle(ov.hEvent);
            return;
        }
    } else if (ok) {
        GetOverlappedResult(pipeHandle, &ov, &bytesRead, FALSE);
    } else {
        CloseHandle(ov.hEvent);
        return;
    }
    CloseHandle(ov.hEvent);

    if (bytesRead != sizeof(header)) return;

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

        OVERLAPPED ov2 = {};
        ov2.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ov2.hEvent) return;

        ok = ReadFile(pipeHandle, &data[0], header.dataLength, nullptr, &ov2);
        if (!ok && GetLastError() == ERROR_IO_PENDING) {
            HANDLE waits[] = { ov2.hEvent, stopEvent_ };
            DWORD wr = WaitForMultipleObjects(2, waits, FALSE, 5000);
            if (wr != WAIT_OBJECT_0) {
                CancelIo(pipeHandle);
                CloseHandle(ov2.hEvent);
                return;
            }
            if (!GetOverlappedResult(pipeHandle, &ov2, &bytesRead, FALSE) ||
                bytesRead != header.dataLength) {
                CloseHandle(ov2.hEvent);
                return;
            }
        } else if (ok) {
            GetOverlappedResult(pipeHandle, &ov2, &bytesRead, FALSE);
        } else {
            CloseHandle(ov2.hEvent);
            return;
        }
        CloseHandle(ov2.hEvent);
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
        case IPCCommand::CMD_SET_LOG_ENABLED:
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

    // Get the thread token (impersonated)
    HANDLE hToken = nullptr;
    if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, FALSE, &hToken)) {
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
        case IPCCommand::CMD_SET_LOG_ENABLED: {
            if (data.empty()) {
                return R"({"error": "Missing enabled flag"})";
            }

            bool enabled = (data[0] != 0);

            // Update logger
            LightweightLogger::Instance().SetEnabled(enabled);

            // Persist only the LogEnabled line. A full Save() from this thread would write the
            // Service's in-memory copy over changes the Manager has just saved (e.g. a new
            // target the engine has not reloaded yet). In-memory settings follow on the next
            // reload of the file.
            const bool persisted = UnLeafConfig::Instance().PersistLogEnabled(enabled);

            // Log the change
            if (enabled) {
                LOG_INFO(L"Service: Log output enabled via IPC");
            } else {
                LOG_INFO(L"Service: Log output disabled via IPC");
            }

            if (!persisted) {
                return R"({"error": "Failed to save log setting to config file"})";
            }
            return R"({"success": true})";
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

    DWORD bytesWritten = 0;

    // Write header
    if (!WriteFile(pipe, &header, sizeof(header), &bytesWritten, nullptr)) {
        return false;
    }

    // Write data
    if (!data.empty()) {
        if (!WriteFile(pipe, data.c_str(),
                       static_cast<DWORD>(data.size()), &bytesWritten, nullptr)) {
            return false;
        }
    }

    FlushFileBuffers(pipe);
    return true;
}

} // namespace unleaf
