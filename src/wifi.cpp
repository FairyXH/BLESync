#include "wifi.h"

#include <bcrypt.h>
#include <cstdlib>
#include <cwctype>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <algorithm>
#include <windows.h>

namespace {

std::string utf8(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring hex(const std::vector<BYTE>& bytes) {
    std::wstringstream out;
    for (BYTE value : bytes) {
        out << std::hex << std::setw(2) << std::setfill(L'0') << static_cast<unsigned>(value);
    }
    return out.str();
}

std::wstring trim_xml(std::wstring value) {
    if (!value.empty() && value.front() == 0xFEFF) value.erase(value.begin());
    std::wstring result;
    result.reserve(value.size());
    bool previous_cr = false;
    for (wchar_t ch : value) {
        if (ch == L'\r') {
            result.push_back(L'\n');
            previous_cr = true;
        } else if (ch == L'\n') {
            if (!previous_cr) result.push_back(ch);
            previous_cr = false;
        } else {
            result.push_back(ch);
            previous_cr = false;
        }
    }
    while (!result.empty() && iswspace(result.front())) result.erase(result.begin());
    while (!result.empty() && iswspace(result.back())) result.pop_back();
    return result;
}

int hex_value(char value) {
    if (value >= '0' && value <= '9') return value - '0';
    if (value >= 'a' && value <= 'f') return value - 'a' + 10;
    if (value >= 'A' && value <= 'F') return value - 'A' + 10;
    return -1;
}

std::wstring hex_to_text(const std::string& hex_value_text) {
    if (hex_value_text.empty() || hex_value_text.size() % 2 != 0) return {};
    std::string bytes;
    bytes.reserve(hex_value_text.size() / 2);
    for (size_t i = 0; i < hex_value_text.size(); i += 2) {
        const int high = hex_value(hex_value_text[i]);
        const int low = hex_value(hex_value_text[i + 1]);
        if (high < 0 || low < 0) return {};
        bytes.push_back(static_cast<char>((high << 4) | low));
    }
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
        static_cast<int>(bytes.size()), nullptr, 0);
    if (size <= 0) return {};
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(),
        static_cast<int>(bytes.size()), result.data(), size);
    return result;
}

bool is_enterprise_profile(const std::wstring& xml) {    return xml.find(L"<useOneX>true</useOneX>") != std::wstring::npos
        || xml.find(L"<authentication>WPA2</authentication>") != std::wstring::npos
        || xml.find(L"<authentication>WPA3ENT</authentication>") != std::wstring::npos
        || xml.find(L"<authentication>WPA</authentication>") != std::wstring::npos;
}

bool write_atomic(const std::filesystem::path& path, const std::string& data) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    const auto temp = path.wstring() + L".tmp";
    HANDLE handle = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(handle, data.data(), static_cast<DWORD>(data.size()), &written, nullptr)
        && written == data.size()
        && FlushFileBuffers(handle);
    CloseHandle(handle);
    if (!ok) {
        DeleteFileW(temp.c_str());
        return false;
    }
    if (!MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

}

bool WifiSyncManager::initialize(const std::filesystem::path& storage, int interval_seconds, bool log_sensitive_names, bool sync_on_enable, bool sync_on_service_start) {
    storage_ = storage / L"wifi";
    profiles_dir_ = storage_ / L"profiles";
    pending_dir_ = storage_ / L"pending";
    tombstones_dir_ = storage_ / L"tombstones";
    interval_seconds_ = std::max(1, interval_seconds);
    log_sensitive_names_ = log_sensitive_names;
    sync_on_enable_ = sync_on_enable;
    sync_on_service_start_ = sync_on_service_start;

    DWORD negotiated = 0;
    const DWORD result = WlanOpenHandle(2, nullptr, &negotiated, &wlan_handle_);
    if (result != ERROR_SUCCESS) return false;
    wlan_version_ = negotiated;
    std::error_code error;
    std::filesystem::create_directories(profiles_dir_, error);
    std::filesystem::create_directories(pending_dir_, error);
    std::filesystem::create_directories(tombstones_dir_, error);
    load_tombstones();
    if (error || !load_global()) {
        WlanCloseHandle(wlan_handle_, nullptr);
        wlan_handle_ = nullptr;
        return false;
    }
    prune_tombstoned_global();
    save_metadata();
    const DWORD notification_result = WlanRegisterNotification(
        wlan_handle_,
        WLAN_NOTIFICATION_SOURCE_ACM,
        TRUE,
        &WifiSyncManager::notification_callback,
        this,
        nullptr,
        nullptr);
    initialized_ = notification_result == ERROR_SUCCESS;
    dirty_ = sync_on_service_start_;
    propagate_pending_ = sync_on_service_start_;
    next_scan_tick_ = sync_on_service_start_ ? 0 : GetTickCount64() + static_cast<uint64_t>(interval_seconds_) * 1000;
    return initialized_;
}

void WifiSyncManager::shutdown() {
    if (wlan_handle_ != nullptr) {
        WlanRegisterNotification(wlan_handle_, WLAN_NOTIFICATION_SOURCE_NONE, FALSE, nullptr, nullptr, nullptr, nullptr);
        WlanCloseHandle(wlan_handle_, nullptr);
    }
    wlan_handle_ = nullptr;
    initialized_ = false;
}

void WifiSyncManager::mark_dirty() {
    dirty_ = true;
    propagate_pending_ = true;
}

bool WifiSyncManager::available() const {
    return initialized_ && wlan_handle_ != nullptr;
}

size_t WifiSyncManager::global_profile_count() const {
    return global_profiles_.size();
}

size_t WifiSyncManager::tombstone_count() const {
    return tombstones_.size();
}

void WifiSyncManager::tick(bool force_scan) {
    std::lock_guard<std::mutex> operation_lock(operation_mutex_);
    if (load_tombstones()) {
        dirty_ = true;
        propagate_pending_ = true;
    }
    if (!available()) return;
    const uint64_t now = GetTickCount64();
    if (!force_scan && !dirty_.load() && now < next_scan_tick_) return;
    prune_tombstoned_global();
    if (!tombstones_.empty()) {
        enforce_tombstones();
    }
    std::vector<WifiProfileRecord> local;
    if (enumerate_local(local)) {
        discover_offline_profiles(local);
        merge_global(local);
        if (propagate_pending_.load() || force_scan) {
            if (propagate()) propagate_pending_ = false;
        }
    }
    dirty_ = false;
    next_scan_tick_ = now + static_cast<uint64_t>(interval_seconds_) * 1000;
}

WifiForgetResult WifiSyncManager::forget_ssid(const std::wstring& ssid, bool global_only) {
    std::lock_guard<std::mutex> operation_lock(operation_mutex_);
    WifiForgetResult result;
    if (ssid.empty()) {
        result.ok = false;
        return result;
    }

    bool changed = false;
    for (auto it = global_profiles_.begin(); it != global_profiles_.end();) {
        if (profile_ssid(it->second.xml) != ssid) {
            ++it;
            continue;
        }

        std::error_code error;
        std::filesystem::remove(profiles_dir_ / profile_filename(it->first), error);
        remove_pending_for(it->first);
        it = global_profiles_.erase(it);
        result.global_removed++;
        changed = true;
    }
    if (changed) save_metadata();
    if (global_only) return result;

    if (!available()) {
        result.ok = false;
        return result;
    }

    PWLAN_INTERFACE_INFO_LIST interfaces = nullptr;
    if (WlanEnumInterfaces(wlan_handle_, nullptr, &interfaces) != ERROR_SUCCESS || interfaces == nullptr) {
        result.ok = false;
        return result;
    }

    for (DWORD i = 0; i < interfaces->dwNumberOfItems; ++i) {
        const GUID interface_guid = interfaces->InterfaceInfo[i].InterfaceGuid;
        PWLAN_PROFILE_INFO_LIST list = nullptr;
        if (WlanGetProfileList(wlan_handle_, &interface_guid, nullptr, &list) != ERROR_SUCCESS || list == nullptr) {
            continue;
        }

        for (DWORD p = 0; p < list->dwNumberOfItems; ++p) {
            const auto& info = list->ProfileInfo[p];
            LPWSTR xml = nullptr;
            DWORD flags = 0;
            DWORD granted = 0;
            if (WlanGetProfile(wlan_handle_, &interface_guid, info.strProfileName, nullptr, &xml, &flags, &granted) != ERROR_SUCCESS ||
                xml == nullptr) {
                continue;
            }

            const std::wstring profile_ssid_value = profile_ssid(xml);
            const std::wstring xml_copy = xml;
            WlanFreeMemory(xml);
            if (profile_ssid_value != ssid) continue;

            // The forget is explicit and immediate: end a matching association first, then repair
            // the registration and delete it. A registry-only ghost needs the rewrite.
            WlanDisconnect(wlan_handle_, &interface_guid, nullptr);
            DWORD reason = 0;
            WlanSetProfile(wlan_handle_, &interface_guid, 0, xml_copy.c_str(), nullptr, TRUE, nullptr, &reason);
            const DWORD deleted = WlanDeleteProfile(wlan_handle_, &interface_guid, info.strProfileName, nullptr);
            if (deleted == ERROR_SUCCESS || deleted == ERROR_FILE_NOT_FOUND || deleted == ERROR_NOT_FOUND) {
                result.profiles_removed++;
            } else {
                result.ok = false;
            }
        }
        WlanFreeMemory(list);
    }

    WlanFreeMemory(interfaces);
    return result;
}

bool WifiSyncManager::discover_offline_profiles(std::vector<WifiProfileRecord>& profiles) {
    const std::filesystem::path root = L"C:\\ProgramData\\Microsoft\\Wlansvc\\Profiles\\Interfaces";
    std::error_code error;
    if (!std::filesystem::exists(root, error)) return !error;
    for (const auto& interface_dir : std::filesystem::directory_iterator(root, error)) {
        if (error || !interface_dir.is_directory()) continue;
        const std::wstring interface_id = interface_dir.path().filename().wstring();
        if (known_interface_guids_.find(interface_id) != known_interface_guids_.end()) continue;
        for (const auto& file : std::filesystem::directory_iterator(interface_dir.path(), error)) {
            if (error || !file.is_regular_file() || file.path().extension() != L".xml") continue;
            std::ifstream input(file.path(), std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(input)), {});
            if (bytes.empty()) continue;
            const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
            if (size <= 0) continue;
            WifiProfileRecord record;
            record.name = file.path().stem().wstring();
            record.xml.resize(size);
            MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), record.xml.data(), size);
            record.hash = sha256_text(trim_xml(record.xml));
            record.observed_tick = GetTickCount64();
            profiles.push_back(std::move(record));
        }
    }
    return true;
}

bool WifiSyncManager::enumerate_local(std::vector<WifiProfileRecord>& profiles) {
    PWLAN_INTERFACE_INFO_LIST interfaces = nullptr;
    const DWORD result = WlanEnumInterfaces(wlan_handle_, nullptr, &interfaces);
    if (result != ERROR_SUCCESS || interfaces == nullptr) return false;
    for (DWORD i = 0; i < interfaces->dwNumberOfItems; ++i) {
        const auto& info = interfaces->InterfaceInfo[i];
        const bool connected = info.isState == wlan_interface_state_connected;
        const std::wstring interface_id = guid_text(info.InterfaceGuid);
        known_interface_guids_.insert(interface_id);
        read_profile_list(info.InterfaceGuid, info.isState, connected, profiles);
    }
    WlanFreeMemory(interfaces);
    return true;
}

bool WifiSyncManager::read_profile_list(const GUID& interface_guid, WLAN_INTERFACE_STATE state, bool connected, std::vector<WifiProfileRecord>& profiles) {
    PWLAN_PROFILE_INFO_LIST list = nullptr;
    if (WlanGetProfileList(wlan_handle_, &interface_guid, nullptr, &list) != ERROR_SUCCESS || list == nullptr) return false;
    for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
        const auto& info = list->ProfileInfo[i];
        LPWSTR xml = nullptr;
        DWORD flags = 0;
        DWORD granted = 0;
        const DWORD result = WlanGetProfile(wlan_handle_, &interface_guid, info.strProfileName, nullptr, &xml, &flags, &granted);
        if (result == ERROR_SUCCESS && xml != nullptr) {
            WifiProfileRecord record;
            record.name = info.strProfileName;
            record.xml = xml;
            record.hash = sha256_text(trim_xml(record.xml));
            record.interface_guid = interface_guid;
            record.interface_state = state;
            record.connected = connected;
            record.user_profile = (flags & WLAN_PROFILE_USER) != 0;
            record.group_policy = (flags & WLAN_PROFILE_GROUP_POLICY) != 0;
            record.granted_access = granted;
            record.observed_tick = GetTickCount64();
            profiles.push_back(std::move(record));
            WlanFreeMemory(xml);
        }
    }
    WlanFreeMemory(list);
    return true;
}

bool WifiSyncManager::merge_global(const std::vector<WifiProfileRecord>& local_profiles) {
    bool changed = false;
    for (const auto& local : local_profiles) {
        if (is_tombstoned(local.hash) || is_ssid_tombstoned(profile_ssid(local.xml))) {
            // An explicit forget wins over any stale copy still visible on an interface.
            continue;
        }
        if (!merge_global_one(local, changed)) return false;
    }
    if (!changed) return true;
    for (const auto& [hash, profile] : global_profiles_) {
        if (!save_global_profile(profile)) return false;
    }
    return save_metadata();
}

// One Global entry per profile identity (name|ssid|auth|encryption|mode). A changed connection mode
// or randomization flag produces a new byte-level hash, but it replaces the previous version of the
// same identity instead of accumulating: the original never-delete rule let two guardians fighting
// over connectionMode grow the store to ~70k files for a handful of SSIDs.
bool WifiSyncManager::merge_global_one(const WifiProfileRecord& local, bool& changed) {
    auto it = global_profiles_.find(local.hash);
    if (it == global_profiles_.end()) {
        WifiGlobalProfile global;
        global.identity = stable_identity(local.name, local.xml);
        global.name = local.name;
        global.xml = local.xml;
        global.hash = local.hash;
        global.last_observed_tick = local.observed_tick;
        global.connected_observed = local.connected;
        global.user_profile = local.user_profile;
        global.group_policy = local.group_policy;
        // An 802.1X profile XML does not contain the current user's EAP credential blob.
        // Replaying it from LocalSystem can therefore erase a working per-user setup and make
        // Windows prompt for credentials. Archive enterprise XML, but leave its ownership to
        // NetworkGuardian (or Windows) and never propagate it across interfaces.
        global.propagatable = !local.group_policy && !is_enterprise_profile(local.xml);
        global.source_interfaces.insert(guid_text(local.interface_guid));
        global_profiles_.emplace(global.hash, std::move(global));
        changed = true;
        converge_identity(global_profiles_[global.hash]);
        return true;
    }

    const bool local_changed = it->second.hash != local.hash;
    it->second.xml = local.xml;
    it->second.hash = local.hash;
    it->second.connected_observed = local.connected;
    it->second.user_profile = local.user_profile;
    it->second.group_policy = local.group_policy;
    it->second.propagatable = !local.group_policy && !is_enterprise_profile(local.xml);
    it->second.last_observed_tick = std::max(it->second.last_observed_tick, local.observed_tick);
    it->second.source_interfaces.insert(guid_text(local.interface_guid));
    changed = changed || local_changed;
    converge_identity(it->second);
    return true;
}

// Drops every other Global entry sharing this identity, keeping the newest one. Older variants of
// the same network carry no information the propagation master selection needs, and keeping them is
// what previously grew the store without bound.
bool WifiSyncManager::converge_identity(const WifiGlobalProfile& current) {
    bool removed = false;
    for (auto it = global_profiles_.begin(); it != global_profiles_.end();) {
        if (it->first == current.hash || it->second.identity != current.identity) {
            ++it;
            continue;
        }

        std::error_code error;
        std::filesystem::remove(profiles_dir_ / profile_filename(it->first), error);
        remove_pending_for(it->first);
        it = global_profiles_.erase(it);
        removed = true;
    }
    if (removed) save_metadata();
    return true;
}

size_t WifiSyncManager::compact_global() {
    prune_tombstoned_global();
    std::map<std::wstring, std::wstring> masters;
    for (const auto& [hash, profile] : global_profiles_) {
        auto it = masters.find(profile.identity);
        if (it == masters.end()) {
            masters.emplace(profile.identity, hash);
            continue;
        }
        const auto& kept = global_profiles_[it->second];
        const bool current_manual = kept.xml.find(L"<connectionMode>manual</connectionMode>") != std::wstring::npos;
        const bool candidate_manual = profile.xml.find(L"<connectionMode>manual</connectionMode>") != std::wstring::npos;
        if ((!current_manual && candidate_manual)
            || (current_manual == candidate_manual
                && ((!kept.connected_observed && profile.connected_observed)
                    || (kept.connected_observed == profile.connected_observed
                        && profile.last_observed_tick > kept.last_observed_tick)))) {
            it->second = hash;
        }
    }

    size_t removed = 0;
    for (const auto& [identity, keepHash] : masters) {
        for (auto it = global_profiles_.begin(); it != global_profiles_.end();) {
            if (it->second.identity != identity || it->first == keepHash) {
                ++it;
                continue;
            }

            std::error_code error;
            std::filesystem::remove(profiles_dir_ / profile_filename(it->first), error);
            remove_pending_for(it->first);
            it = global_profiles_.erase(it);
            removed++;
        }
    }
    if (removed > 0) save_metadata();
    return removed;
}

bool WifiSyncManager::load_global() {
    global_profiles_.clear();
    std::error_code error;
    if (!std::filesystem::exists(profiles_dir_, error)) return !error;
    for (const auto& entry : std::filesystem::directory_iterator(profiles_dir_, error)) {
        if (error || !entry.is_regular_file() || entry.path().extension() != L".xml") continue;
        std::ifstream input(entry.path(), std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(input)), {});
        if (bytes.empty()) continue;
        int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        if (size <= 0) continue;
        std::wstring xml(size, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), static_cast<int>(bytes.size()), xml.data(), size);
        WifiGlobalProfile profile;
        profile.xml = xml;
        profile.hash = sha256_text(trim_xml(xml));
        profile.name = extract_tag(xml, L"name");
        if (profile.name.empty()) profile.name = entry.path().stem().wstring();
        profile.identity = stable_identity(profile.name, xml);
        profile.propagatable = !is_enterprise_profile(xml);
        global_profiles_[profile.hash] = std::move(profile);
    }
    return true;
}

bool WifiSyncManager::save_global_profile(const WifiGlobalProfile& profile) {
    const auto path = profiles_dir_ / profile_filename(profile.hash);
    return write_atomic(path, utf8(profile.xml));
}

bool WifiSyncManager::save_metadata() {
    std::wstring content = L"[WiFi]\r\nProfileCount=" + std::to_wstring(global_profiles_.size()) + L"\r\n";
    for (const auto& [identity, profile] : global_profiles_) {
        content += L"ProfileHash=" + profile.hash + L"\r\n";
    }
    return write_atomic(storage_ / L"metadata.ini", utf8(content));
}

bool WifiSyncManager::propagate() {
    PWLAN_INTERFACE_INFO_LIST interfaces = nullptr;
    if (WlanEnumInterfaces(wlan_handle_, nullptr, &interfaces) != ERROR_SUCCESS || interfaces == nullptr) return false;

    std::map<std::wstring, const WifiGlobalProfile*> masters;
    for (const auto& [_, profile] : global_profiles_) {
        if (!profile.propagatable || is_tombstoned(profile.hash) ||
            is_ssid_tombstoned(profile_ssid(profile.xml))) continue;
        auto it = masters.find(profile.name);
        if (it == masters.end()) {
            masters.emplace(profile.name, &profile);
            continue;
        }
        const WifiGlobalProfile* current = it->second;
        const bool current_manual = current->xml.find(L"<connectionMode>manual</connectionMode>") != std::wstring::npos;
        const bool candidate_manual = profile.xml.find(L"<connectionMode>manual</connectionMode>") != std::wstring::npos;
        // Manual mode is an explicit policy decision (NetworkGuardian uses it to stop several
        // adapters auto-joining one SSID). Never let an older connected/auto variant overwrite it.
        if ((!current_manual && candidate_manual)
            || (current_manual == candidate_manual
                && ((!current->connected_observed && profile.connected_observed)
                    || (current->connected_observed == profile.connected_observed
                        && profile.last_observed_tick > current->last_observed_tick)))) {
            it->second = &profile;
        }
    }

    bool ok = true;
    for (const auto& [_, profile] : masters) {
        for (DWORD i = 0; i < interfaces->dwNumberOfItems; ++i) {
            const auto& info = interfaces->InterfaceInfo[i];
            if (!set_profile_on_interface(info.InterfaceGuid, *profile)) ok = false;
        }
    }
    WlanFreeMemory(interfaces);
    return ok;
}

bool WifiSyncManager::set_profile_on_interface(const GUID& interface_guid, const WifiGlobalProfile& profile) {
    if (is_enterprise_profile(profile.xml)) return true;
    DWORD reason = 0;
    const DWORD result = WlanSetProfile(
        wlan_handle_,
        &interface_guid,
        0,
        profile.xml.c_str(),
        nullptr,
        TRUE,
        nullptr,
        &reason);
    if (result == ERROR_SUCCESS) return true;
    const auto pending = pending_dir_ / (profile_filename(profile.hash) + L"." + guid_text(interface_guid) + L".pending");
    write_atomic(pending, utf8(profile.hash));
    return false;
}

bool WifiSyncManager::load_tombstones() {
    std::map<std::wstring, uint64_t> next;
    std::set<std::wstring> next_ssids;
    std::error_code error;
    if (std::filesystem::exists(tombstones_dir_, error)) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        for (const auto& entry : std::filesystem::directory_iterator(tombstones_dir_, error)) {
            if (error || !entry.is_regular_file() || entry.path().extension() != L".tombstone") continue;
            std::wstring hash = entry.path().stem().wstring();
            std::transform(hash.begin(), hash.end(), hash.begin(),
                [](wchar_t value) { return static_cast<wchar_t>(std::towlower(value)); });
            if (hash.empty()) continue;

            std::ifstream input(entry.path(), std::ios::binary);
            std::string bytes((std::istreambuf_iterator<char>(input)), {});
            uint64_t expires = 0;
            const auto marker = bytes.find("expires=");
            if (marker != std::string::npos) {
                expires = std::strtoull(bytes.c_str() + marker + 8, nullptr, 10);
            }
            if (expires != 0 && now > expires) {
                std::error_code remove_error;
                std::filesystem::remove(entry.path(), remove_error);
                continue;
            }

            const auto ssid_marker = bytes.find("ssid_hex=");
            if (ssid_marker != std::string::npos) {
                const auto start = ssid_marker + 9;
                const auto end = bytes.find_first_of("\r\n", start);
                const auto ssid = hex_to_text(bytes.substr(start,
                    end == std::string::npos ? std::string::npos : end - start));
                if (!ssid.empty()) next_ssids.insert(ssid);
            }

            next[hash] = expires;
        }
    }

    const bool changed = next != tombstones_ || next_ssids != tombstoned_ssids_;
    tombstones_ = std::move(next);
    tombstoned_ssids_ = std::move(next_ssids);
    return changed;
}

bool WifiSyncManager::is_tombstoned(const std::wstring& hash) const {
    std::wstring key = hash;
    std::transform(key.begin(), key.end(), key.begin(),
        [](wchar_t value) { return static_cast<wchar_t>(std::towlower(value)); });
    return tombstones_.find(key) != tombstones_.end();
}

bool WifiSyncManager::is_ssid_tombstoned(const std::wstring& ssid) const {
    return !ssid.empty() && tombstoned_ssids_.find(ssid) != tombstoned_ssids_.end();
}

std::wstring WifiSyncManager::profile_ssid(const std::wstring& xml) {
    const auto config = xml.find(L"<SSIDConfig");
    if (config == std::wstring::npos) return {};
    const auto ssid = xml.find(L"<SSID", config);
    if (ssid == std::wstring::npos) return {};
    const auto name = xml.find(L"<name>", ssid);
    if (name == std::wstring::npos) return {};
    const auto end = xml.find(L"</name>", name);
    if (end == std::wstring::npos) return {};
    return xml.substr(name + 6, end - name - 6);
}

void WifiSyncManager::remove_pending_for(const std::wstring& hash) {
    std::error_code error;
    if (!std::filesystem::exists(pending_dir_, error)) return;
    const std::wstring prefix = profile_filename(hash) + L".";
    for (const auto& entry : std::filesystem::directory_iterator(pending_dir_, error)) {
        if (error || !entry.is_regular_file()) continue;
        if (entry.path().filename().wstring().rfind(prefix, 0) != 0) continue;
        std::error_code remove_error;
        std::filesystem::remove(entry.path(), remove_error);
    }
}

bool WifiSyncManager::prune_tombstoned_global() {
    bool changed = false;
    for (auto it = global_profiles_.begin(); it != global_profiles_.end();) {
        if (!is_tombstoned(it->first) && !is_ssid_tombstoned(profile_ssid(it->second.xml))) {
            ++it;
            continue;
        }

        std::error_code error;
        std::filesystem::remove(profiles_dir_ / profile_filename(it->first), error);
        remove_pending_for(it->first);
        it = global_profiles_.erase(it);
        changed = true;
    }

    if (changed) save_metadata();
    return true;
}

bool WifiSyncManager::enforce_tombstones() {
    if (tombstones_.empty() && tombstoned_ssids_.empty()) return true;
    PWLAN_INTERFACE_INFO_LIST interfaces = nullptr;
    if (WlanEnumInterfaces(wlan_handle_, nullptr, &interfaces) != ERROR_SUCCESS || interfaces == nullptr) {
        return false;
    }

    bool ok = true;
    for (DWORD i = 0; i < interfaces->dwNumberOfItems; ++i) {
        const GUID interface_guid = interfaces->InterfaceInfo[i].InterfaceGuid;
        PWLAN_PROFILE_INFO_LIST list = nullptr;
        if (WlanGetProfileList(wlan_handle_, &interface_guid, nullptr, &list) != ERROR_SUCCESS || list == nullptr) {
            continue;
        }

        for (DWORD p = 0; p < list->dwNumberOfItems; ++p) {
            const auto& info = list->ProfileInfo[p];
            LPWSTR xml = nullptr;
            DWORD flags = 0;
            DWORD granted = 0;
            if (WlanGetProfile(wlan_handle_, &interface_guid, info.strProfileName, nullptr, &xml, &flags, &granted) != ERROR_SUCCESS ||
                xml == nullptr) {
                continue;
            }

            const std::wstring hash = sha256_text(trim_xml(xml));
            const std::wstring ssid = profile_ssid(xml);
            const std::wstring xml_copy = xml;
            WlanFreeMemory(xml);
            if (!is_tombstoned(hash) && !is_ssid_tombstoned(ssid)) continue;

            // A profile whose XML file disappeared can survive as a registry-only ghost. Re-writing
            // the same document materializes the registration, then WlanDeleteProfile removes it.
            DWORD reason = 0;
            WlanSetProfile(wlan_handle_, &interface_guid, 0, xml_copy.c_str(), nullptr, TRUE, nullptr, &reason);
            const DWORD deleted = WlanDeleteProfile(wlan_handle_, &interface_guid, info.strProfileName, nullptr);
            if (deleted != ERROR_SUCCESS && deleted != ERROR_FILE_NOT_FOUND && deleted != ERROR_NOT_FOUND) {
                ok = false;
            }
        }
        WlanFreeMemory(list);
    }

    WlanFreeMemory(interfaces);
    return ok;
}

void WifiSyncManager::notification(const WLAN_NOTIFICATION_DATA* data) {
    if (data == nullptr || data->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM) return;
    const bool enable_event = data->NotificationCode == wlan_notification_acm_autoconf_enabled
        || data->NotificationCode == wlan_notification_acm_interface_arrival
        || data->NotificationCode == wlan_notification_acm_connection_complete
        || data->NotificationCode == wlan_notification_acm_profile_change;
    if (enable_event && sync_on_enable_) {
        mark_dirty();
    }
}

void WINAPI WifiSyncManager::notification_callback(PWLAN_NOTIFICATION_DATA data, PVOID context) {
    if (context != nullptr) static_cast<WifiSyncManager*>(context)->notification(data);
}

std::wstring WifiSyncManager::extract_tag(const std::wstring& xml, const std::wstring& tag) {
    const std::wstring open = L"<" + tag + L">";
    const std::wstring close = L"</" + tag + L">";
    const size_t begin = xml.find(open);
    if (begin == std::wstring::npos) return {};
    const size_t value_begin = begin + open.size();
    const size_t end = xml.find(close, value_begin);
    if (end == std::wstring::npos) return {};
    return xml.substr(value_begin, end - value_begin);
}

std::wstring WifiSyncManager::stable_identity(const std::wstring& name, const std::wstring& xml) {
    const std::wstring ssid = extract_tag(xml, L"name");
    const std::wstring authentication = extract_tag(xml, L"authentication");
    const std::wstring encryption = extract_tag(xml, L"encryption");
    const std::wstring connection_mode = extract_tag(xml, L"connectionMode");
    return name + L"|" + ssid + L"|" + authentication + L"|" + encryption + L"|" + connection_mode;
}

std::wstring WifiSyncManager::sha256_text(const std::wstring& text) {
    const std::string bytes = utf8(text);
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    DWORD object_size = 0;
    DWORD returned = 0;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0
        || BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size), &returned, 0) != 0) {
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
        return {};
    }
    std::vector<BYTE> object(object_size);
    std::vector<BYTE> digest(32);
    const bool ok = BCryptCreateHash(algorithm, &hash, object.data(), object.size(), nullptr, 0, 0) == 0
        && BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())), static_cast<ULONG>(bytes.size()), 0) == 0
        && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0;
    if (hash) BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    return ok ? hex(digest) : L"";
}

std::wstring WifiSyncManager::guid_text(const GUID& guid) {
    wchar_t buffer[64]{};
    return StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer))) > 0 ? buffer : L"unknown";
}

std::wstring WifiSyncManager::profile_filename(const std::wstring& hash) {
    return hash + L".xml";
}

bool WifiSyncManager::same_guid(const GUID& a, const GUID& b) {
    return IsEqualGUID(a, b) != FALSE;
}
