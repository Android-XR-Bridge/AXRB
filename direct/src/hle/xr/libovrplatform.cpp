// Meta's Platform SDK (libovrplatformloader.so) for a PC without Meta's
// services: the platform initializes, the user is entitled to the app and
// logged in (as a local player), and every other request completes with an
// error, as when the network is unreachable -- what games are written to
// handle. Results reach the game the SDK's way: requests return an ID at once
// and a message for it is queued for ovr_PopMessage.
//
// Requests are the ovr_<Area>_<Verb> functions whose ovrMessage_<Area>_<Verb>
// is a message type (Meta's published OVR_MessageType.h); other unknown
// functions are accessors of payloads that never exist here and return 0.

#include "xr_libraries.h"

#include "../hle.h"
#include "../libc.h"

#include "../../log.h"

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>

namespace axrb::hle {

namespace {
using namespace libc;

// ovrMessageType values of the requests (OVR_MessageType.h, Platform SDK v77).
const std::pair<const char*, uint32_t> kRequestTypes[] = {
    {"AbuseReport_ReportRequestHandled", 0x4B8EFC86}, {"Achievements_AddCount", 0x03E76231},
    {"Achievements_AddFields", 0x14AA2129}, {"Achievements_GetAllDefinitions", 0x03D3458D},
    {"Achievements_GetAllProgress", 0x4F9FDE1D}, {"Achievements_GetDefinitionsByName", 0x629101BC},
    {"Achievements_GetNextAchievementDefinitionArrayPage", 0x2A7DD255},
    {"Achievements_GetNextAchievementProgressArrayPage", 0x2F42E727}, {"Achievements_GetProgressByName", 0x152663B1},
    {"Achievements_Unlock", 0x593CCBDD}, {"ApplicationLifecycle_GetRegisteredPIDs", 0x04E5CF62},
    {"ApplicationLifecycle_GetSessionKey", 0x3AAF591D}, {"ApplicationLifecycle_RegisterSessionKey", 0x4DB6AFF8},
    {"Application_CancelAppDownload", 0x7C2060DE}, {"Application_CheckAppDownloadProgress", 0x5534A924},
    {"Application_GetVersion", 0x68670A0E}, {"Application_InstallAppUpdateAndRelaunch", 0x14806B85},
    {"Application_LaunchOtherApp", 0x54E2D1F8}, {"Application_StartAppDownload", 0x44FC006E},
    {"AssetFile_Delete", 0x6D5D7886}, {"AssetFile_DeleteById", 0x5AE8CD52}, {"AssetFile_DeleteByName", 0x420AC1CF},
    {"AssetFile_Download", 0x11449FC5}, {"AssetFile_DownloadById", 0x2D008992}, {"AssetFile_DownloadByName", 0x6336CEFA},
    {"AssetFile_DownloadCancel", 0x080AD3C7}, {"AssetFile_DownloadCancelById", 0x51659514},
    {"AssetFile_DownloadCancelByName", 0x446AECFA}, {"AssetFile_GetList", 0x4AFC6F74}, {"AssetFile_Status", 0x02D32F60},
    {"AssetFile_StatusById", 0x5D955D38}, {"AssetFile_StatusByName", 0x41CFDA50}, {"Avatar_LaunchAvatarEditor", 0x05F1E153},
    {"Challenges_Create", 0x6859D641}, {"Challenges_DeclineInvite", 0x568E76C0}, {"Challenges_Delete", 0x264885CA},
    {"Challenges_Get", 0x77584EF3}, {"Challenges_GetEntries", 0x121AB45F}, {"Challenges_GetEntriesAfterRank", 0x08891A7F},
    {"Challenges_GetEntriesByIds", 0x316509DC}, {"Challenges_GetList", 0x43264356},
    {"Challenges_GetNextChallenges", 0x5B7CA1B6}, {"Challenges_GetNextEntries", 0x7F4CA0C6},
    {"Challenges_GetPreviousChallenges", 0x0EB4040D}, {"Challenges_GetPreviousEntries", 0x78C90470},
    {"Challenges_Join", 0x21248069}, {"Challenges_Leave", 0x296116E5}, {"Challenges_UpdateInfo", 0x1175BE60},
    {"Cowatching_GetNextCowatchViewerArrayPage", 0x1D403932}, {"Cowatching_GetPresenterData", 0x49864735},
    {"Cowatching_GetViewersData", 0x5CD7A24F}, {"Cowatching_IsInSession", 0x651B4884},
    {"Cowatching_JoinSession", 0x6388A554}, {"Cowatching_LaunchInviteDialog", 0x22933297},
    {"Cowatching_LeaveSession", 0x3C9E46CD}, {"Cowatching_RequestToPresent", 0x7F79BCAA},
    {"Cowatching_ResignFromPresenting", 0x4B49C202}, {"Cowatching_SetPresenterData", 0x6D1C8906},
    {"Cowatching_SetViewerData", 0x3CDBE826}, {"DeviceApplicationIntegrity_GetIntegrityToken", 0x3271ABDA},
    {"Entitlement_GetIsViewerEntitled", 0x186B58B1}, {"GroupPresence_Clear", 0x6DAA9CC3},
    {"GroupPresence_GetInvitableUsers", 0x234BC3F1}, {"GroupPresence_GetNextApplicationInviteArrayPage", 0x04F8C0F2},
    {"GroupPresence_GetSentInvites", 0x08260AB1}, {"GroupPresence_LaunchInvitePanel", 0x0F9ECF9F},
    {"GroupPresence_LaunchMultiplayerErrorDialog", 0x2955AF24}, {"GroupPresence_LaunchRejoinDialog", 0x1577036F},
    {"GroupPresence_LaunchRosterPanel", 0x35728882}, {"GroupPresence_SendInvites", 0x0DCBD364},
    {"GroupPresence_Set", 0x675F5C24}, {"GroupPresence_SetDeeplinkMessageOverride", 0x521ADF0D},
    {"GroupPresence_SetDestination", 0x4C5B268A}, {"GroupPresence_SetIsJoinable", 0x2A8F1055},
    {"GroupPresence_SetLobbySession", 0x48FF55BE}, {"GroupPresence_SetMatchSession", 0x314C84B8},
    {"IAP_ConsumePurchase", 0x1FBB72D9}, {"IAP_GetNextProductArrayPage", 0x1BD94AAF},
    {"IAP_GetNextPurchaseArrayPage", 0x47570A95}, {"IAP_GetProductsBySKU", 0x7E9ACAF5},
    {"IAP_GetViewerPurchases", 0x3A0F8419}, {"IAP_GetViewerPurchasesDurableCache", 0x63599E2B},
    {"IAP_LaunchCheckoutFlow", 0x3F9B0D0D}, {"LanguagePack_GetCurrent", 0x1F90F0D5},
    {"LanguagePack_SetCurrent", 0x5B4FBBE0}, {"Leaderboard_Get", 0x6AD44EF8}, {"Leaderboard_GetEntries", 0x5DB3474C},
    {"Leaderboard_GetEntriesAfterRank", 0x18378BEF}, {"Leaderboard_GetEntriesByIds", 0x39607BFC},
    {"Leaderboard_GetNextEntries", 0x4E207CD9}, {"Leaderboard_GetNextLeaderboardArrayPage", 0x35F6769B},
    {"Leaderboard_GetPreviousEntries", 0x4901DAC0}, {"Leaderboard_WriteEntry", 0x117FC8FE},
    {"Leaderboard_WriteEntryWithSupplementaryMetric", 0x72C692FA}, {"Media_ShareToFacebook", 0x00E38AEF},
    {"Notification_MarkAsRead", 0x717259E3}, {"Party_GetCurrent", 0x47933760}, {"PushNotification_Register", 0x663A8B5F},
    {"RichPresence_Clear", 0x57B752B3}, {"RichPresence_GetDestinations", 0x586F2D14},
    {"RichPresence_GetNextDestinationArrayPage", 0x67367F45}, {"RichPresence_Set", 0x3C147509},
    {"UserAgeCategory_Get", 0x21CBE0C0}, {"UserAgeCategory_Report", 0x2E4DD8D6}, {"User_Get", 0x6BCF9E47},
    {"User_GetAccessToken", 0x06A85ABE}, {"User_GetBlockedUsers", 0x7D201556}, {"User_GetLinkedAccounts", 0x5793F456},
    {"User_GetLoggedInUser", 0x436F345D}, {"User_GetLoggedInUserFriends", 0x587C2A8D},
    {"User_GetLoggedInUserManagedInfo", 0x70BA3AEE}, {"User_GetNextBlockedUserArrayPage", 0x7C2AFDCB},
    {"User_GetNextUserArrayPage", 0x267CF743}, {"User_GetNextUserCapabilityArrayPage", 0x2309F399},
    {"User_GetOrgScopedID", 0x18F0B01B}, {"User_GetSdkAccounts", 0x67526A83}, {"User_GetUserProof", 0x22810483},
    {"User_LaunchBlockFlow", 0x6FD62528}, {"User_LaunchFriendRequestFlow", 0x0904B598},
    {"User_LaunchUnblockFlow", 0x14A22A97}, {"Voip_GetMicrophoneAvailability", 0x744CE345},
    {"Voip_SetSystemVoipSuppressed", 0x453FC9AA},
};
// The response to ovr_PlatformInitializeAndroidAsynchronous (OVR_Platform.h).
constexpr uint32_t kPlatformInitializeAsync = 0x1AD307B4;
constexpr uint32_t kEntitlement = 0x186B58B1, kLoggedInUser = 0x436F345D, kUserGet = 0x6BCF9E47;
constexpr uint64_t kLocalUserId = 0x4158524200000001ull;  // "AXRB" + 1

// Guest-readable strings that live as long as the process.
const char* guest_text(const std::string& s) {
    static std::mutex lock;
    static std::unordered_map<std::string, const char*> strings;
    std::lock_guard<std::mutex> held(lock);
    auto it = strings.find(s);
    if (it != strings.end()) return it->second;
    char* copy = gstrdup(s.c_str());
    strings.emplace(s, copy);
    return copy;
}

struct User {
    uint64_t id = kLocalUserId;
};
User g_local_user;

struct Message {
    uint32_t type = 0;
    uint64_t request = 0;
    bool error = false;
    std::string error_message;
    User* user = nullptr;
    int32_t initialize_result = 0;  // ovrPlatformInitializeResult (0: success)
};

std::mutex g_lock;
std::deque<Message*> g_queue;
std::atomic<uint64_t> g_next_request{1};

uint64_t queue(uint32_t type, bool error, User* user = nullptr) {
    auto* m = new Message;
    m->type = type;
    m->request = g_next_request.fetch_add(1);
    m->error = error;
    if (error) m->error_message = "Meta's platform services are not available on this PC";
    m->user = user;
    std::lock_guard<std::mutex> held(g_lock);
    g_queue.push_back(m);
    return m->request;
}

Message* message(uint64_t handle) { return reinterpret_cast<Message*>(handle); }

int32_t initialize_android_(u64, u64, u64) { return 0; }  // ovrPlatformInitialize_Success
uint64_t initialize_android_async_(u64, u64, u64) { return queue(kPlatformInitializeAsync, false); }
// Unity's wrappers (Oculus.Platform's Core.Initialize/AsyncInitialize).
int32_t unity_init_(u64) { return 0; }
uint64_t unity_init_async_(u64) { return queue(kPlatformInitializeAsync, false); }
int32_t is_initialized_() { return 1; }
uint64_t logged_in_user_id_() { return kLocalUserId; }
const char* logged_in_user_locale_() { return guest_text("en_US"); }
uint64_t entitlement_() { return queue(kEntitlement, false); }
uint64_t logged_in_user_() { return queue(kLoggedInUser, false, &g_local_user); }
uint64_t user_get_(uint64_t id) { return id == kLocalUserId ? queue(kUserGet, false, &g_local_user) : queue(kUserGet, true); }

uint64_t pop_message_() {
    std::lock_guard<std::mutex> held(g_lock);
    if (g_queue.empty()) return 0;
    Message* m = g_queue.front();
    g_queue.pop_front();
    return reinterpret_cast<uint64_t>(m);
}
void free_message_(uint64_t h) { delete message(h); }
uint32_t message_type_(uint64_t h) { return h ? message(h)->type : 0; }
int32_t message_is_error_(uint64_t h) { return h && message(h)->error; }
uint64_t message_request_(uint64_t h) { return h ? message(h)->request : 0; }
uint64_t message_error_(uint64_t h) { return h && message(h)->error ? h : 0; }  // the message is its error
uint64_t message_user_(uint64_t h) { return h ? reinterpret_cast<uint64_t>(message(h)->user) : 0; }
uint64_t message_platform_initialize_(uint64_t h) { return h && message(h)->type == kPlatformInitializeAsync ? h : 0; }
int32_t platform_initialize_result_(uint64_t h) { return h ? message(h)->initialize_result : -1; }
uint64_t message_native_(uint64_t h) { return h; }
const char* message_string_(uint64_t) { return guest_text(""); }
const char* error_message_(uint64_t h) { return guest_text(h ? message(h)->error_message : std::string()); }
int32_t error_code_(uint64_t h) { return h ? 1 : 0; }  // ovrError_Unknown-like
int32_t error_http_code_(uint64_t h) { return h ? 503 : 0; }

uint64_t user_id_(uint64_t user) { return user ? reinterpret_cast<User*>(user)->id : 0; }
const char* user_name_(uint64_t) { return guest_text("Player"); }
const char* user_empty_(uint64_t) { return guest_text(""); }

// ovrID_FromString(ovrID* out, const char* text), ovrID_ToString(char* out, size_t size, ovrID id).
int32_t id_from_string_(uint64_t* out, const char* text) {
    if (!out || !text) return 0;
    char* end = nullptr;
    *out = std::strtoull(text, &end, 10);
    return end && *end == 0;
}
int32_t id_to_string_(char* out, uint64_t size, uint64_t id) {
    if (!out || !size) return 0;
    const std::string s = std::to_string(id);
    if (s.size() + 1 > size) return 0;
    std::memcpy(out, s.c_str(), s.size() + 1);
    return 1;
}

}  // namespace

void xr::register_libovrplatform() {
    HostLibrary& lib = host_library("libovrplatformloader.so");
    lib.fn<&initialize_android_>("ovr_PlatformInitializeAndroid");
    lib.fn<&initialize_android_async_>("ovr_PlatformInitializeAndroidAsynchronous");
    lib.fn<&unity_init_>("ovr_UnityInitWrapper");
    lib.fn<&unity_init_async_>("ovr_UnityInitWrapperAsynchronous");
    lib.fn<&is_initialized_>("ovr_IsPlatformInitialized");
    lib.fn<&logged_in_user_id_>("ovr_GetLoggedInUserID");
    lib.fn<&logged_in_user_locale_>("ovr_GetLoggedInUserLocale");
    lib.fn<&entitlement_>("ovr_Entitlement_GetIsViewerEntitled");
    lib.fn<&logged_in_user_>("ovr_User_GetLoggedInUser");
    lib.fn<&user_get_>("ovr_User_Get");
    lib.fn<&pop_message_>("ovr_PopMessage");
    lib.fn<&free_message_>("ovr_FreeMessage");
    lib.fn<&message_type_>("ovr_Message_GetType");
    lib.fn<&message_is_error_>("ovr_Message_IsError");
    lib.fn<&message_request_>("ovr_Message_GetRequestID");
    lib.fn<&message_error_>("ovr_Message_GetError");
    lib.fn<&message_user_>("ovr_Message_GetUser");
    lib.fn<&message_platform_initialize_>("ovr_Message_GetPlatformInitialize");
    lib.fn<&platform_initialize_result_>("ovr_PlatformInitialize_GetResult");
    lib.fn<&message_native_>("ovr_Message_GetNativeMessage");
    lib.fn<&message_string_>("ovr_Message_GetString");
    lib.fn<&error_message_>("ovr_Error_GetMessage");
    lib.fn<&error_message_>("ovr_Error_GetDisplayableMessage");
    lib.fn<&error_code_>("ovr_Error_GetCode");
    lib.fn<&error_http_code_>("ovr_Error_GetHttpCode");
    lib.fn<&user_id_>("ovr_User_GetID");
    lib.fn<&user_name_>("ovr_User_GetOculusID");
    lib.fn<&user_name_>("ovr_User_GetDisplayName");
    for (const char* empty : {"ovr_User_GetImageUrl", "ovr_User_GetSmallImageUrl", "ovr_User_GetPresence",
                              "ovr_User_GetPresenceDeeplinkMessage", "ovr_User_GetPresenceDestinationApiName",
                              "ovr_User_GetPresenceLobbySessionId", "ovr_User_GetPresenceMatchSessionId",
                              "ovr_User_GetInviteToken"})
        lib.function(empty, bind<&user_empty_>());
    lib.fn<&id_from_string_>("ovrID_FromString");
    lib.fn<&id_to_string_>("ovrID_ToString");

    static std::unordered_map<std::string, uint32_t> requests;
    for (const auto& [name, type] : kRequestTypes) requests.emplace(std::string("ovr_") + name, type);
    lib.set_resolver([&lib](const std::string& name) -> uint64_t {
        if (name.rfind("ovr", 0) != 0) return 0;
        auto it = requests.find(name);
        if (it != requests.end()) {
            const uint32_t type = it->second;
            return host_trampoline("libovrplatformloader.so:" + name, [type, name](HostCall& call) {
                static std::atomic<int> logged{0};
                if (logged.fetch_add(1) < 50) LOGI("ovrplatform", "%s: not available offline", name.c_str());
                call.ret(queue(type, true));
            }, HostCallMode::InJit);
        }
        // An accessor of a payload or a setting: nothing to report.
        return host_trampoline("libovrplatformloader.so:" + name, [name](HostCall& call) {
            static std::mutex lock;
            static std::unordered_map<std::string, bool> seen;
            {
                std::lock_guard<std::mutex> held(lock);
                if (!seen[name]) {
                    seen[name] = true;
                    LOGI("ovrplatform", "%s: 0", name.c_str());
                }
            }
            call.ret(0);
            call.set_v(0, {0, 0});  // floating-point results come back in v0
        }, HostCallMode::InJit);
    });
    (void)lib;
}

}  // namespace axrb::hle
