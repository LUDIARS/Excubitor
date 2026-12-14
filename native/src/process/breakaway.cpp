#include "process/breakaway.hpp"

#include "common/node_path.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>

#include <cmath>
#include <filesystem>
#include <regex>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <wbemidl.h>
#include <wrl/client.h>
#else
#include <climits>
#include <unistd.h>

extern char** environ;
#endif

namespace excubitor::process {
namespace {

using lapilli::Json;

std::string upper_ascii(std::string text) {
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return text;
}

/** bound(): the base64 payloads (the spec carries credentials) redacted, then cut at 400. */
std::string bound(const std::string& value, std::size_t limit = 400) {
    static const std::regex encoded("[A-Za-z0-9+/=]{64,}");
    const std::string redacted = std::regex_replace(value, encoded, "[redacted]");
    const std::u16string units = lapilli::text::to_utf16(redacted);
    if (units.size() <= limit) return redacted;
    return lapilli::text::to_utf8(std::u16string_view(units).substr(0, limit)) + "\xE2\x80\xA6";
}

std::optional<long long> safe_integer(const Json& value) {
    if (value.is_number_integer()) {
        const long long number = value.get<long long>();
        if (number > 9007199254740991LL || number < -9007199254740991LL) return std::nullopt;
        return number;
    }
    if (value.is_number_float()) {
        const double number = value.get<double>();
        if (std::isfinite(number) && std::floor(number) == number && std::fabs(number) <= 9007199254740991.0) {
            return static_cast<long long>(number);
        }
    }
    return std::nullopt;
}

/** String(value) for the messages that quote an invalid pid. */
std::string js_string(const Json* value) {
    if (value == nullptr) return "undefined";
    if (value->is_string()) return value->get<std::string>();
    return lapilli::json::stringify(*value);
}

EnvList process_environment() {
    EnvList env;
#ifdef _WIN32
    wchar_t* block = GetEnvironmentStringsW();
    if (block == nullptr) return env;
    for (const wchar_t* entry = block; *entry != L'\0'; entry += wcslen(entry) + 1) {
        const std::wstring wide(entry);
        // Per-drive "=C:" entries are hidden from process.env.
        if (wide.empty() || wide[0] == L'=') continue;
        const std::string text = lapilli::text::to_utf8(std::u16string(wide.begin(), wide.end()));
        const std::size_t equals = text.find('=');
        if (equals == std::string::npos) continue;
        env.emplace_back(text.substr(0, equals), text.substr(equals + 1));
    }
    FreeEnvironmentStringsW(block);
#else
    for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
        const std::string text(*entry);
        const std::size_t equals = text.find('=');
        if (equals == std::string::npos || equals == 0) continue;
        env.emplace_back(text.substr(0, equals), text.substr(equals + 1));
    }
#endif
    return env;
}

} // namespace

std::string encode_launch_spec(const LaunchSpec& spec) {
    Json json = Json::object();
    json["command"] = spec.command;
    json["args"] = spec.args;
    json["shell"] = spec.shell;
    if (spec.cwd) json["cwd"] = *spec.cwd;
    json["stdoutPath"] = spec.stdout_path;
    json["stderrPath"] = spec.stderr_path;
    json["resultPath"] = spec.result_path;
    return lapilli::crypto::base64_encode(lapilli::json::stringify(json));
}

LaunchSpec parse_launch_spec(const std::string& json_text) {
    const auto parsed = lapilli::json::try_parse(json_text);
    if (!parsed) throw std::runtime_error("breakaway launch spec is not valid JSON");
    if (!parsed->is_object()) throw std::runtime_error("breakaway launch spec must be a JSON object");
    const Json& record = *parsed;
    const auto require_string = [&](const char* key) {
        const auto found = record.find(key);
        if (found == record.end() || !found->is_string() || found->get<std::string>().empty()) {
            throw std::runtime_error(std::string("breakaway launch spec is missing ") + key);
        }
        return found->get<std::string>();
    };
    LaunchSpec spec;
    const auto args = record.find("args");
    if (args == record.end() || !args->is_array()) throw std::runtime_error("breakaway launch spec args must be an array of strings");
    for (const auto& arg : *args) {
        if (!arg.is_string()) throw std::runtime_error("breakaway launch spec args must be an array of strings");
        spec.args.push_back(arg.get<std::string>());
    }
    const auto shell = record.find("shell");
    if (shell == record.end() || !shell->is_boolean()) throw std::runtime_error("breakaway launch spec shell must be a boolean");
    spec.shell = shell->get<bool>();
    const auto cwd = record.find("cwd");
    if (cwd != record.end()) {
        if (!cwd->is_string()) throw std::runtime_error("breakaway launch spec cwd must be a string when present");
        spec.cwd = cwd->get<std::string>();
    }
    spec.command = require_string("command");
    spec.stdout_path = require_string("stdoutPath");
    spec.stderr_path = require_string("stderrPath");
    spec.result_path = require_string("resultPath");
    return spec;
}

LaunchSpecRead read_launch_spec(const EnvList& env) {
    std::optional<std::string> encoded;
    for (const auto& [key, value] : env) {
        if (key == kBreakawaySpecEnv) encoded = value;
    }
    if (!encoded) {
        for (const auto& [key, value] : env) {
            if (upper_ascii(key) == kBreakawaySpecEnv) {
                encoded = value;
                break;
            }
        }
    }
    if (!encoded || encoded->empty()) {
        throw std::runtime_error(std::string(kBreakawaySpecEnv) + " is not set; nothing to launch");
    }
    // Buffer.from(x, 'base64') is lenient; a broken value fails at the JSON step as in Node.
    const auto decoded = lapilli::crypto::base64_decode(*encoded);
    LaunchSpecRead read{parse_launch_spec(decoded.value_or("")), {}};
    for (const auto& entry : env) {
        if (upper_ascii(entry.first) != kBreakawaySpecEnv) read.child_env.push_back(entry);
    }
    return read;
}

void write_launch_result(const std::string& result_path, std::optional<long long> pid, const std::string& error) {
    Json json = Json::object();
    if (pid) json["pid"] = *pid;
    else json["error"] = error;
    const std::string temporary = result_path + ".tmp";
    lapilli::fs::write_file(lapilli::fs::from_utf8(temporary), lapilli::json::stringify(json), false);
    std::filesystem::rename(lapilli::fs::from_utf8(temporary), lapilli::fs::from_utf8(result_path));
}

long long parse_launch_result(const std::string& json_text) {
    const auto parsed = lapilli::json::try_parse(json_text);
    if (!parsed) throw SpawnError("breakaway launcher result is not valid JSON: " + bound(json_text));
    if (!parsed->is_object()) throw SpawnError("breakaway launcher result must be a JSON object");
    const auto error = parsed->find("error");
    if (error != parsed->end() && error->is_string()) {
        throw SpawnError("breakaway launcher could not start the service: " + bound(error->get<std::string>()));
    }
    const auto pid = parsed->find("pid");
    const auto value = pid == parsed->end() ? std::nullopt : safe_integer(*pid);
    if (!value || *value <= 0) {
        throw SpawnError("breakaway launcher returned an invalid pid: " + js_string(pid == parsed->end() ? nullptr : &*pid));
    }
    return *value;
}

int launch_breakaway_child(const LaunchSpec& spec, const EnvList& child_env,
                           const std::function<long long(const SpawnRequest&)>& start) {
    SpawnRequest request{spec.command, spec.args, spec.shell, spec.cwd, child_env, spec.stdout_path, spec.stderr_path};
    try {
        write_launch_result(spec.result_path, start(request));
        return 0;
    } catch (const std::exception& error) {
        // Node's helper reports "spawn failed: <reason>".
        write_launch_result(spec.result_path, std::nullopt, std::string("spawn failed: ") + error.what());
        return 1;
    }
}

int run_breakaway_launcher() {
    try {
        const LaunchSpecRead read = read_launch_spec(process_environment());
        return launch_breakaway_child(read.spec, read.child_env);
    } catch (const std::exception&) {
        // Without a readable spec there is no result file to write to; the supervisor times out
        // waiting and reports the launcher pid. The message is not printed: it could carry the spec.
        return 2;
    }
}

std::string quote_command_line_token(const std::string& value) {
    if (value.find('"') != std::string::npos) {
        throw SpawnError("breakaway spawn cannot quote an argument containing a double quote: " + value);
    }
    if (value.empty() || value.find_first_of(" \t\r\n\v\f") != std::string::npos) return "\"" + value + "\"";
    return value;
}

std::string wmi_return_reason(long long code) {
    switch (code) {
    case 2:
        return "access denied";
    case 3:
        return "insufficient privilege";
    case 8:
        return "unknown failure";
    case 9:
        return "path not found";
    case 21:
        return "invalid parameter";
    default:
        return "unrecognized return value";
    }
}

std::string current_executable_path() {
#ifdef _WIN32
    std::wstring buffer(MAX_PATH, L'\0');
    while (true) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) return {};
        if (length < buffer.size()) {
            buffer.resize(length);
            break;
        }
        buffer.resize(buffer.size() * 2);
    }
    return lapilli::text::to_utf8(std::u16string(buffer.begin(), buffer.end()));
#else
    char buffer[PATH_MAX];
    const ssize_t length = readlink("/proc/self/exe", buffer, sizeof buffer - 1);
    return length > 0 ? std::string(buffer, static_cast<std::size_t>(length)) : std::string();
#endif
}

#ifdef _WIN32

namespace {

using Microsoft::WRL::ComPtr;

std::wstring widen(const std::string& text) {
    const std::u16string units = lapilli::text::to_utf16(text);
    return std::wstring(units.begin(), units.end());
}

std::string hresult_text(HRESULT hr) {
    char buffer[16];
    std::snprintf(buffer, sizeof buffer, "0x%08lX", static_cast<unsigned long>(hr));
    return buffer;
}

void check(HRESULT hr, const char* step) {
    if (FAILED(hr)) throw SpawnError(std::string("Win32_Process.Create via WMI failed at ") + step + " (HRESULT " + hresult_text(hr) + ")");
}

/** A BSTR owned for one call. */
class Bstr {
public:
    explicit Bstr(const std::wstring& text) : value_(SysAllocStringLen(text.data(), static_cast<UINT>(text.size()))) {}
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    ~Bstr() { SysFreeString(value_); }
    BSTR get() const { return value_; }

private:
    BSTR value_;
};

class Variant {
public:
    Variant() { VariantInit(&value_); }
    Variant(const Variant&) = delete;
    Variant& operator=(const Variant&) = delete;
    ~Variant() { VariantClear(&value_); }
    VARIANT* get() { return &value_; }
    const VARIANT* operator->() const { return &value_; }

private:
    VARIANT value_;
};

void put_int(IWbemClassObject* object, const wchar_t* name, LONG number, const char* step) {
    Variant value;
    value.get()->vt = VT_I4;
    value.get()->lVal = number;
    check(object->Put(name, 0, value.get(), 0), step);
}

void put_string(IWbemClassObject* object, const wchar_t* name, const std::string& text, const char* step) {
    Variant value;
    value.get()->vt = VT_BSTR;
    value.get()->bstrVal = SysAllocString(widen(text).c_str());
    check(object->Put(name, 0, value.get(), 0), step);
}

long long get_int(IWbemClassObject* object, const wchar_t* name) {
    Variant value;
    if (FAILED(object->Get(name, 0, value.get(), nullptr, nullptr))) return -1;
    switch (value->vt) {
    case VT_I4:
        return value->lVal;
    case VT_UI4:
        return value->ulVal;
    case VT_I2:
        return value->iVal;
    default:
        return -1;
    }
}

/** COM for the calling thread; kept as it was if the thread already chose a model. */
class ComScope {
public:
    ComScope() {
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        owned_ = SUCCEEDED(hr);
        if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) check(hr, "CoInitializeEx");
        const HRESULT security = CoInitializeSecurity(nullptr, -1, nullptr, nullptr, RPC_C_AUTHN_LEVEL_DEFAULT,
                                                      RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE, nullptr);
        if (FAILED(security) && security != RPC_E_TOO_LATE) check(security, "CoInitializeSecurity");
    }
    ComScope(const ComScope&) = delete;
    ComScope& operator=(const ComScope&) = delete;
    ~ComScope() {
        if (owned_) CoUninitialize();
    }

private:
    bool owned_ = false;
};

} // namespace

WmiCreateResult wmi_create_process(const std::string& command_line, const std::optional<std::string>& cwd, const EnvList& env) {
    ComScope com;
    WmiCreateResult result;
    {
        ComPtr<IWbemLocator> locator;
        check(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator,
                               reinterpret_cast<void**>(locator.GetAddressOf())),
              "CoCreateInstance(WbemLocator)");
        ComPtr<IWbemServices> services;
        const Bstr root(L"ROOT\\CIMV2");
        check(locator->ConnectServer(root.get(), nullptr, nullptr, nullptr, 0, nullptr, nullptr, services.GetAddressOf()),
              "ConnectServer(ROOT\\CIMV2)");
        check(CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL,
                                RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE),
              "CoSetProxyBlanket");

        const Bstr process_name(L"Win32_Process");
        const Bstr startup_name(L"Win32_ProcessStartup");
        const Bstr method_name(L"Create");
        ComPtr<IWbemClassObject> process_class;
        check(services->GetObject(process_name.get(), 0, nullptr, process_class.GetAddressOf(), nullptr), "GetObject(Win32_Process)");
        ComPtr<IWbemClassObject> signature;
        check(process_class->GetMethod(L"Create", 0, signature.GetAddressOf(), nullptr), "GetMethod(Create)");
        ComPtr<IWbemClassObject> parameters;
        check(signature->SpawnInstance(0, parameters.GetAddressOf()), "SpawnInstance(Create parameters)");

        ComPtr<IWbemClassObject> startup_class;
        check(services->GetObject(startup_name.get(), 0, nullptr, startup_class.GetAddressOf(), nullptr),
              "GetObject(Win32_ProcessStartup)");
        ComPtr<IWbemClassObject> startup;
        check(startup_class->SpawnInstance(0, startup.GetAddressOf()), "SpawnInstance(Win32_ProcessStartup)");
        // ShowWindow=0 (SW_HIDE); CreateFlags=8 (DETACHED_PROCESS): the launcher gets no console,
        // so no terminal hand-off opens a window (design.md §17.7).
        put_int(startup.Get(), L"ShowWindow", 0, "Put(ShowWindow)");
        put_int(startup.Get(), L"CreateFlags", 8, "Put(CreateFlags)");
        {
            SAFEARRAY* array = SafeArrayCreateVector(VT_BSTR, 0, static_cast<ULONG>(env.size()));
            if (array == nullptr) check(E_OUTOFMEMORY, "SafeArrayCreateVector");
            Variant value;
            value.get()->vt = VT_ARRAY | VT_BSTR;
            value.get()->parray = array;
            for (LONG index = 0; index < static_cast<LONG>(env.size()); ++index) {
                const auto& [key, text] = env[static_cast<std::size_t>(index)];
                BSTR entry = SysAllocString(widen(key + "=" + text).c_str());
                const HRESULT hr = SafeArrayPutElement(array, &index, entry);
                SysFreeString(entry);
                check(hr, "SafeArrayPutElement");
            }
            check(startup->Put(L"EnvironmentVariables", 0, value.get(), 0), "Put(EnvironmentVariables)");
        }

        put_string(parameters.Get(), L"CommandLine", command_line, "Put(CommandLine)");
        if (cwd && !cwd->empty()) put_string(parameters.Get(), L"CurrentDirectory", *cwd, "Put(CurrentDirectory)");
        {
            Variant value;
            value.get()->vt = VT_UNKNOWN;
            value.get()->punkVal = startup.Get();
            startup->AddRef();
            check(parameters->Put(L"ProcessStartupInformation", 0, value.get(), 0), "Put(ProcessStartupInformation)");
        }

        ComPtr<IWbemClassObject> output;
        check(services->ExecMethod(process_name.get(), method_name.get(), 0, nullptr, parameters.Get(), output.GetAddressOf(),
                                   nullptr),
              "ExecMethod(Create)");
        result.return_value = get_int(output.Get(), L"ReturnValue");
        result.pid = get_int(output.Get(), L"ProcessId");
    }
    return result;
}

#else

WmiCreateResult wmi_create_process(const std::string&, const std::optional<std::string>&, const EnvList&) {
    throw SpawnError("Win32_Process.Create is only available on Windows");
}

#endif

BreakawayDeps default_breakaway_deps() {
    BreakawayDeps deps;
    deps.read_result = [](const std::string& path) -> std::optional<std::string> {
        const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 1u << 20);
        if (read.status == lapilli::fs::ReadStatus::missing) return std::nullopt;
        if (read.status != lapilli::fs::ReadStatus::ok) throw SpawnError("cannot read " + path + ": " + read.error);
        return read.bytes;
    };
    deps.remove_result = [](const std::string& path) {
        std::error_code ignored;
        std::filesystem::remove(lapilli::fs::from_utf8(path), ignored);
    };
    deps.sleep = [](std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); };
    return deps;
}

long long spawn_outside_job(const SpawnRequest& request, const BreakawayDeps& given) {
    BreakawayDeps deps = given;
    const BreakawayDeps defaults = default_breakaway_deps();
    if (!deps.read_result) deps.read_result = defaults.read_result;
    if (!deps.remove_result) deps.remove_result = defaults.remove_result;
    if (!deps.sleep) deps.sleep = defaults.sleep;
    if (!deps.create) deps.create = wmi_create_process;
    const std::string result_path = !deps.result_path.empty()
                                        ? deps.result_path
                                        : node_path::join(node_path::dirname(request.stdout_path),
                                                          ".breakaway-" + lapilli::crypto::random_hex(16) + ".json");
    LaunchSpec spec{request.command, request.args, request.shell, request.cwd, request.stdout_path, request.stderr_path,
                    result_path};
    const std::string command_line = !deps.launcher_command_line.empty()
                                         ? deps.launcher_command_line
                                         : quote_command_line_token(current_executable_path()) + " " + kBreakawayLaunchCommand;
    EnvList launcher_env;
    for (const auto& entry : request.env) {
        // A catalog value of any case must not replace the control spec or reach the service.
        if (upper_ascii(entry.first) != kBreakawaySpecEnv) launcher_env.push_back(entry);
    }
    launcher_env.emplace_back(kBreakawaySpecEnv, encode_launch_spec(spec));

    struct RemoveResult {
        const BreakawayDeps& deps;
        const std::string& path;
        ~RemoveResult() {
            try {
                deps.remove_result(path);
            } catch (...) {
            }
        }
    } remove{deps, result_path};

    const WmiCreateResult launcher = deps.create(command_line, request.cwd, launcher_env);
    if (launcher.return_value != 0) {
        throw SpawnError("Win32_Process.Create failed with ReturnValue=" + std::to_string(launcher.return_value) + " (" +
                         wmi_return_reason(launcher.return_value) + ")");
    }
    if (launcher.pid <= 0) throw SpawnError("Win32_Process.Create returned an invalid ProcessId: " + std::to_string(launcher.pid));

    const auto deadline = std::chrono::steady_clock::now() + deps.result_timeout;
    while (true) {
        if (auto json = deps.read_result(result_path)) return parse_launch_result(*json);
        if (std::chrono::steady_clock::now() >= deadline) {
            throw SpawnError("breakaway launcher (pid=" + std::to_string(launcher.pid) + ") did not report a pid within " +
                             std::to_string(deps.result_timeout.count()) + "ms");
        }
        deps.sleep(deps.poll_interval);
    }
}

} // namespace excubitor::process
