#pragma execution_character_set("utf-8")
#include "LlamaServer.hpp"
#include "../I18n.hpp"
#include "core/Logger.hpp"

#include <chrono>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <cstring>
#include <cerrno>
#endif

#include <wx/stdpaths.h>
#include <wx/filename.h>

#include "http.h"

namespace LinguaAlpaca {

static std::string join_path(const common_http_url& parts, const std::string& path) {
    if (parts.path.empty() || parts.path == "/") {
        return path;
    }
    std::string prefix = parts.path;
    if (prefix.back() == '/') {
        prefix.pop_back();
    }
    return prefix + path;
}

std::string LlamaServer::FindLlamaServerBinary() {
    try {
        wxString appPath = wxStandardPaths::Get().GetExecutablePath();
        wxFileName fn(appPath);
        std::filesystem::path appDir = fn.GetPath().ToStdWstring();

        std::vector<std::filesystem::path> candidates = {
            appDir / "llama-server",
            appDir / "llama-server.exe",
            appDir / ".." / ".." / ".." / "llama-server",
            appDir / ".." / "bin" / "llama-server",
            appDir / ".." / "bin" / "Release" / "llama-server",
            appDir / ".." / "bin" / "Debug" / "llama-server",
            appDir / "bin" / "llama-server",
            appDir / "bin" / "Release" / "llama-server",
            appDir / "bin" / "Debug" / "llama-server",
            appDir / ".." / "bin" / "Debug" / "llama-server.exe",
            appDir / ".." / "bin" / "Release" / "llama-server.exe",
            appDir / "bin" / "Debug" / "llama-server.exe",
            appDir / "bin" / "Release" / "llama-server.exe"
        };

        for (const auto& candidate : candidates) {
            std::error_code ec;
            if (std::filesystem::exists(candidate, ec)) {
                return std::filesystem::canonical(candidate, ec).string();
            }
        }
    } catch (...) {
        // Ignore resolution exception and fallback
    }

#ifdef _WIN32
    return "llama-server.exe";
#else
    return "llama-server";
#endif
}

LlamaServer::LlamaServer() = default;

LlamaServer::~LlamaServer() {
    Stop();
}

std::string LlamaServer::GetCurrentModelPath() const {
    std::lock_guard<std::mutex> lock(m_configMutex);
    return m_config.modelPath;
}

std::string LlamaServer::GetCurrentMmprojPath() const {
    std::lock_guard<std::mutex> lock(m_configMutex);
    return m_config.mmprojPath;
}

#ifdef _WIN32
void LlamaServer::StartLogReader(HANDLE hReadPipe) {
    m_logThread = std::thread([hReadPipe]() {
        char buffer[2048];
        DWORD bytesRead = 0;
        std::string lineBuffer;

        while (ReadFile(hReadPipe, buffer, sizeof(buffer) - 1, &bytesRead, NULL) && bytesRead > 0) {
            buffer[bytesRead] = '\0';
            lineBuffer.append(buffer, bytesRead);

            size_t pos;
            while ((pos = lineBuffer.find('\n')) != std::string::npos) {
                std::string line = lineBuffer.substr(0, pos);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (!line.empty()) {
                    LogLevel lvl = LogLevel::Info;
                    if (line.find("error") != std::string::npos || line.find("ERR") != std::string::npos) {
                        lvl = LogLevel::Error;
                    } else if (line.find("warn") != std::string::npos || line.find("WARN") != std::string::npos) {
                        lvl = LogLevel::Warning;
                    }
                    Logger::GetInstance().Log(lvl, "llama.cpp", line);
                }
                lineBuffer.erase(0, pos + 1);
            }
        }

        if (!lineBuffer.empty()) {
            if (lineBuffer.back() == '\r') lineBuffer.pop_back();
            if (!lineBuffer.empty()) {
                Logger::GetInstance().Log(LogLevel::Info, "llama.cpp", lineBuffer);
            }
        }

        CloseHandle(hReadPipe);
    });
}
#else
void LlamaServer::StartLogReader(int fd) {
    m_logThread = std::thread([fd]() {
        char buffer[2048];
        std::string lineBuffer;

        ssize_t bytesRead = 0;
        while ((bytesRead = read(fd, buffer, sizeof(buffer) - 1)) > 0) {
            buffer[bytesRead] = '\0';
            lineBuffer.append(buffer, bytesRead);

            size_t pos;
            while ((pos = lineBuffer.find('\n')) != std::string::npos) {
                std::string line = lineBuffer.substr(0, pos);
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                if (!line.empty()) {
                    LogLevel lvl = LogLevel::Info;
                    if (line.find("error") != std::string::npos || line.find("ERR") != std::string::npos) {
                        lvl = LogLevel::Error;
                    } else if (line.find("warn") != std::string::npos || line.find("WARN") != std::string::npos) {
                        lvl = LogLevel::Warning;
                    }
                    Logger::GetInstance().Log(lvl, "llama.cpp", line);
                }
                lineBuffer.erase(0, pos + 1);
            }
        }

        if (!lineBuffer.empty()) {
            if (lineBuffer.back() == '\r') lineBuffer.pop_back();
            if (!lineBuffer.empty()) {
                Logger::GetInstance().Log(LogLevel::Info, "llama.cpp", lineBuffer);
            }
        }

        close(fd);
    });
}
#endif

void LlamaServer::CleanupProcess() {
#ifdef _WIN32
    if (m_hProcess != NULL) {
        TerminateProcess(m_hProcess, 0);
        WaitForSingleObject(m_hProcess, 1500);
        CloseHandle(m_hProcess);
        m_hProcess = NULL;
    }
    if (m_hJob != NULL) {
        CloseHandle(m_hJob);
        m_hJob = NULL;
    }
    m_processId = 0;
#else
    if (m_childPid > 0) {
        kill(m_childPid, SIGTERM);
        int status = 0;
        int waited = 0;
        while (waited < 15) {
            pid_t p = waitpid(m_childPid, &status, WNOHANG);
            if (p == m_childPid || p == -1) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            waited++;
        }
        if (waitpid(m_childPid, &status, WNOHANG) == 0) {
            kill(m_childPid, SIGKILL);
            waitpid(m_childPid, &status, 0);
        }
        m_childPid = 0;
    }
#endif

    if (m_logThread.joinable()) {
        if (std::this_thread::get_id() != m_logThread.get_id()) {
            m_logThread.join();
        } else {
            m_logThread.detach();
        }
    }
}

bool LlamaServer::Start(const ServerConfig& config) {
    if (IsAlive()) {
        return true; // Already running
    }

    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        m_config = config;
    }

    // Pick a free port if port <= 0
    if (config.port <= 0) {
        m_port = common_http_get_free_port();
        if (m_port <= 0) {
            LOG_ERROR("LlamaServer", "Failed to find an available HTTP port.");
            return false;
        }
    } else {
        m_port = config.port;
    }

    std::string serverExe = FindLlamaServerBinary();
    if (!std::filesystem::exists(serverExe)) {
        LOG_ERROR("LlamaServer", "llama-server executable not found: " + serverExe);
        return false;
    }

    m_baseUrl = "http://" + config.host + ":" + std::to_string(m_port);
    m_isStopping.store(false, std::memory_order_release);

    std::ostringstream cmd;
    cmd << "\"" << serverExe << "\""
        << " --host " << config.host
        << " --port " << m_port
        << " -m \"" << config.modelPath << "\""
        << " -ngl " << config.ngl
        << " --no-webui --jinja";

    int slotCtx = config.ctxSize > 0 ? config.ctxSize : 4096;
    if (!config.mmprojPath.empty() && slotCtx < 4096) {
        slotCtx = 4096; // 视觉多模态模型每个槽位至少保证 4096 上下文，防止图像切片提示词截断溢出
    }
    int parallel = (std::clamp)(config.parallel, 1, 4);
    int totalCtx = slotCtx * parallel;
    cmd << " -c " << totalCtx;

    if (parallel > 1) {
        cmd << " -np " << parallel;
    }
    if (config.threads > 0) {
        cmd << " -t " << config.threads;
    }
    if (!config.mmprojPath.empty()) {
        cmd << " --mmproj \"" << config.mmprojPath << "\"";
        if (config.mmprojOffload) {
            cmd << " --mmproj-offload";
        } else {
            cmd << " --no-mmproj-offload";
        }
    }

    std::string cmdStr = cmd.str();
    LOG_INFO("LlamaServer", "Launching child process: " + cmdStr);

#ifdef _WIN32
    // Setup anonymous pipe for stdout/stderr redirection
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(SECURITY_ATTRIBUTES);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    HANDLE hStdOutRead = NULL;
    HANDLE hStdOutWrite = NULL;

    if (!CreatePipe(&hStdOutRead, &hStdOutWrite, &sa, 0)) {
        LOG_ERROR("LlamaServer", "CreatePipe failed with error: " + std::to_string(GetLastError()));
        return false;
    }
    SetHandleInformation(hStdOutRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = hStdOutWrite;
    si.hStdError = hStdOutWrite;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    std::wstring cmdW = wxString::FromUTF8(cmdStr).ToStdWstring();
    std::vector<wchar_t> cmdBuf(cmdW.begin(), cmdW.end());
    cmdBuf.push_back(L'\0');

    BOOL success = CreateProcessW(
        NULL,
        cmdBuf.data(),
        NULL,
        NULL,
        TRUE,
        CREATE_NO_WINDOW,
        NULL,
        NULL,
        &si,
        &pi
    );

    // Parent must close its copy of the write handle so EOF works when child exits
    CloseHandle(hStdOutWrite);

    if (!success) {
        DWORD err = GetLastError();
        LOG_ERROR("LlamaServer", "CreateProcessW failed with error: " + std::to_string(err));
        CloseHandle(hStdOutRead);
        return false;
    }

    CloseHandle(pi.hThread);

    // Windows Job Object to guarantee child cleanup when parent closes/crashes
    m_hJob = CreateJobObjectW(NULL, NULL);
    if (m_hJob) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = { 0 };
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(m_hJob, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        AssignProcessToJobObject(m_hJob, pi.hProcess);
    }

    m_hProcess = pi.hProcess;
    m_processId = pi.dwProcessId;
    m_isAlive.store(true, std::memory_order_release);

    StartLogReader(hStdOutRead);
    return true;
#else
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        LOG_ERROR("LlamaServer", "pipe() failed: " + std::string(strerror(errno)));
        return false;
    }

    std::vector<std::string> args = {
        serverExe,
        "--host", config.host,
        "--port", std::to_string(m_port),
        "-m", config.modelPath,
        "-ngl", std::to_string(config.ngl),
        "--no-webui",
        "--jinja"
    };
    args.push_back("-c");
    args.push_back(std::to_string(totalCtx));
    if (parallel > 1) {
        args.push_back("-np");
        args.push_back(std::to_string(parallel));
    }
    if (config.threads > 0) {
        args.push_back("-t");
        args.push_back(std::to_string(config.threads));
    }
    if (!config.mmprojPath.empty()) {
        args.push_back("--mmproj");
        args.push_back(config.mmprojPath);
        if (config.mmprojOffload) {
            args.push_back("--mmproj-offload");
        } else {
            args.push_back("--no-mmproj-offload");
        }
    }

    pid_t pid = fork();
    if (pid < 0) {
        LOG_ERROR("LlamaServer", "fork() failed: " + std::string(strerror(errno)));
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }

    if (pid == 0) {
        // Child process
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[1]);

        std::vector<char*> c_args;
        for (auto& s : args) {
            c_args.push_back(const_cast<char*>(s.c_str()));
        }
        c_args.push_back(nullptr);

        execv(serverExe.c_str(), c_args.data());
        _exit(127);
    }

    // Parent process
    close(pipefd[1]);
    m_childPid = pid;
    m_isAlive.store(true, std::memory_order_release);
    StartLogReader(pipefd[0]);
    return true;
#endif
}

void LlamaServer::Stop() {
    if (m_isStopping.exchange(true)) {
        return;
    }

    LOG_INFO("LlamaServer", "Terminating llama-server child process...");
    CleanupProcess();
    m_isAlive.store(false, std::memory_order_release);
    m_isStopping.store(false, std::memory_order_release);
}

bool LlamaServer::IsAlive() const {
    if (!m_isAlive.load(std::memory_order_acquire)) {
        return false;
    }

#ifdef _WIN32
    if (m_hProcess != NULL) {
        DWORD exitCode = 0;
        if (GetExitCodeProcess(m_hProcess, &exitCode)) {
            if (exitCode != STILL_ACTIVE) {
                return false;
            }
        }
    }
#else
    if (m_childPid > 0) {
        int status = 0;
        pid_t p = waitpid(m_childPid, &status, WNOHANG);
        if (p == m_childPid || (p == -1 && errno == ECHILD)) {
            return false;
        }
    }
#endif
    return true;
}

bool LlamaServer::QueryHealth(ServerStatusInfo& outInfo) const {
    outInfo.port = m_port;
    outInfo.baseUrl = m_baseUrl;

    if (!IsAlive() || m_baseUrl.empty()) {
        outInfo.state = ServerHealthState::Offline;
        outInfo.message = TR_STD("core.server.not_started");
        return false;
    }

    try {
        auto [cli, parts] = common_http_client(m_baseUrl);
        cli.set_connection_timeout(1, 0);
        cli.set_read_timeout(1, 500);

        auto res = cli.Get(join_path(parts, "/health"));
        if (!res) {
            outInfo.state = ServerHealthState::Loading;
            outInfo.message = TR_STD("core.server.starting");
            return false;
        }

        if (res->status == 200) {
            outInfo.state = ServerHealthState::Ready;
            outInfo.message = TR_STD("core.server.ready");
            return true;
        } else if (res->status == 503) {
            outInfo.state = ServerHealthState::Loading;
            outInfo.message = TR_STD("core.server.loading_weights");
            return false;
        } else {
            outInfo.state = ServerHealthState::Error;
            outInfo.message = TR_FMT_STD("core.server.http_error", res->status);
            return false;
        }
    } catch (const std::exception& e) {
        outInfo.state = ServerHealthState::Loading;
        outInfo.message = TR_FMT_STD("core.server.probing", e.what());
        return false;
    } catch (...) {
        outInfo.state = ServerHealthState::Loading;
        outInfo.message = TR_STD("core.server.waiting");
        return false;
    }
}

bool LlamaServer::WaitUntilReady(
    int timeoutSec,
    const std::function<bool()>& shouldAbort,
    const std::function<void(const std::string& status)>& onStatus) {
    if (!IsAlive()) return false;

    std::string lastMsg;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeoutSec);
    while (std::chrono::steady_clock::now() < deadline) {
        if (shouldAbort && shouldAbort()) {
            return false;
        }
        if (!IsAlive() || m_isStopping.load(std::memory_order_acquire)) {
            LOG_ERROR("LlamaServer", "llama-server process exited unexpectedly or was terminated.");
            return false;
        }

        ServerStatusInfo info;
        if (QueryHealth(info)) {
            if (info.state == ServerHealthState::Ready) {
                LOG_INFO("LlamaServer", "Server is ready at " + m_baseUrl);
                if (onStatus) onStatus(TR_FMT_STD("core.server.ready_port", m_port));
                return true;
            }
        }
        if (!info.message.empty() && info.message != lastMsg) {
            lastMsg = info.message;
            if (onStatus) onStatus(lastMsg);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(150));
    }

    return false;
}

bool LlamaServer::EnsureModelRunning(
    const ServerConfig& config,
    const std::function<void(const std::string& status)>& onStatus,
    const std::function<bool()>& shouldAbort) {
    
    bool sameConfig = false;
    {
        std::lock_guard<std::mutex> lock(m_configMutex);
        sameConfig = (m_config.modelPath == config.modelPath &&
                      m_config.mmprojPath == config.mmprojPath &&
                      m_config.mmprojOffload == config.mmprojOffload &&
                      m_config.ngl == config.ngl &&
                      m_config.port == config.port &&
                      m_config.ctxSize == config.ctxSize &&
                      m_config.threads == config.threads);
    }

    if (IsAlive() && sameConfig) {
        ServerStatusInfo info;
        if (QueryHealth(info) && info.state == ServerHealthState::Ready) {
            if (onStatus) onStatus(TR_FMT_STD("core.server.ready_port", m_port));
            return true;
        }
    }

    if (shouldAbort && shouldAbort()) {
        return false;
    }

    if (onStatus) {
        onStatus(TR_STD("core.server.launching"));
    }

    Stop();

    if (shouldAbort && shouldAbort()) {
        return false;
    }

    if (!Start(config)) {
        if (onStatus) onStatus(TR_STD("core.server.launch_failed"));
        return false;
    }

    if (onStatus) {
        onStatus(TR_FMT_STD("core.server.loading_port", m_port));
    }

    bool ready = WaitUntilReady(45, shouldAbort, onStatus);
    if (ready) {
        if (onStatus) onStatus(TR_STD("core.server.model_ready"));
    } else {
        if (onStatus && (!shouldAbort || !shouldAbort())) {
            onStatus(TR_STD("core.server.load_timeout"));
        }
    }
    return ready;
}

int LlamaServer::GetPort() const {
    return m_port;
}

std::string LlamaServer::GetBaseUrl() const {
    return m_baseUrl;
}

ServerConfig LlamaServer::GetConfig() const {
    std::lock_guard<std::mutex> lock(m_configMutex);
    return m_config;
}

} // namespace LinguaAlpaca
