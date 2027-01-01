// In-game chat output through the game's own chat Blueprints (BPChatSystem).
// Found with the function tracer: Send Chat Message -> Send Chat Message Server ->
// Chat_System_C:Push Item -> Chat_MainWidget_C:Push Item (draws the line).
#include "chat.h"

#include <windows.h>

#include <cstring>
#include <vector>

#include "console.h"
#include "engine.h"
#include "hooks.h"
#include "log.h"
#include "reflect.h"

namespace pl::chat {
namespace {
using ue::UObject;

constexpr const char* kChatClass = "/Game/BPChatSystem/Blueprints/Chat_System.Chat_System_C";
UObject* g_chat = nullptr;
int32_t g_chatIndex = -1;
std::wstring g_group;  // chat group of g_chat, from Get Current Group

std::wstring Widen(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// Points an FString at our own buffer for the duration of a call. Blueprints only read
// these input parameters, and the engine does not free parameters passed to ProcessEvent.
void SetFString(uint8_t* params, const ue::PropInfo& p, std::wstring& text) {
    auto* s = reinterpret_cast<ue::FString*>(params + p.offset);
    s->Data = text.data();  // std::wstring keeps a terminating zero after size()
    s->Num = s->Max = static_cast<int32_t>(text.size()) + 1;
}

UObject* OwningCharacter(UObject* chat) {
    ue::PropInfo p;
    return ue::FindProperty(chat, "Owning Character", p) ? ue::Read<UObject*>(chat, p.offset) : nullptr;
}

UObject* FindChat() {
    if (g_chat && ue::ObjectAt(g_chatIndex) == g_chat) return g_chat;  // still alive
    g_chat = nullptr;
    g_group.clear();
    // Compare class pointers, not names: building a name for each of ~265k objects froze
    // the game for ~10 s on the first ChatPrint.
    const ULONGLONG started = GetTickCount64();
    UObject* chatClass = ue::FindObjectByPath(kChatClass);
    if (!chatClass) return nullptr;
    UObject* fallback = nullptr;
    int32_t fallbackIndex = -1;
    for (int32_t i = 0, n = ue::ObjectCount(); i < n; ++i) {
        UObject* o = ue::ObjectAt(i);
        if (!o || o->Class != chatClass) continue;
        if (ue::ObjectName(o).rfind("Default__", 0) == 0) continue;  // class template, not a real chat
        if (OwningCharacter(o)) {  // prefer the chat that belongs to a player
            g_chat = o;
            g_chatIndex = i;
            break;
        }
        if (!fallback) fallback = o, fallbackIndex = i;
    }
    if (!g_chat && fallback) g_chat = fallback, g_chatIndex = fallbackIndex;
    if (!g_chat) return nullptr;

    // Current group, e.g. the global channel. The engine allocates the returned string;
    // it is copied once per chat object and left allocated (a few bytes).
    if (UObject* fn = ue::FindFunction(g_chat, "Get Current Group")) {
        ue::PropInfo p;
        std::vector<uint8_t> buf(static_cast<size_t>(ue::ParamsSize(fn)) + 16, 0);
        if (ue::FindProperty(fn, "Group", p)) {
            ue::g.ProcessEvent(g_chat, fn, buf.data());
            const auto* s = reinterpret_cast<const ue::FString*>(buf.data() + p.offset);
            if (s->Data && s->Num > 1) g_group.assign(s->Data, static_cast<size_t>(s->Num - 1));
        }
    }
    Log("Chat output: using %s (group \"%s\", found in %llu ms)", ue::PathName(g_chat).c_str(),
        Narrow(g_group).c_str(), GetTickCount64() - started);
    return g_chat;
}

void PrintNow(const std::string& utf8) {
    UObject* chat = FindChat();
    if (!chat) {
        Log("ChatPrint: no chat loaded yet (load a save first): %s", utf8.c_str());
        return;
    }
    // Draw through the chat window widget: Chat_MainWidget_C:Push Item(SteamId, Group, Text,
    // UserName), all strings. Chat_System_C:Push Item is NOT used: its From:/To: objects feed
    // Blueprint array checks (muted players); passing the wrong object type crashed the game.
    ue::PropInfo widgetProp;
    UObject* widget = ue::FindProperty(chat, "Chat Widget", widgetProp) ? ue::Read<UObject*>(chat, widgetProp.offset) : nullptr;
    if (!widget) {
        Log("ChatPrint: the chat window is not created yet: %s", utf8.c_str());
        return;
    }
    UObject* fn = ue::FindFunction(widget, "Push Item");
    ue::PropInfo steamId, group, text, userName;
    if (!fn || !ue::FindProperty(fn, "SteamId", steamId) || !ue::FindProperty(fn, "Group", group) ||
        !ue::FindProperty(fn, "Text", text) || !ue::FindProperty(fn, "UserName", userName) ||
        steamId.type != "StrProperty" || group.type != "StrProperty" || text.type != "StrProperty" ||
        userName.type != "StrProperty") {
        Log("ChatPrint: chat window Push Item not found or changed (game updated?)");
        return;
    }
    std::vector<uint8_t> params(static_cast<size_t>(ue::ParamsSize(fn)) + 16, 0);
    std::wstring emptyId, emptyName;
    std::wstring groupText = g_group;
    std::wstring line = Widen(utf8);
    SetFString(params.data(), steamId, emptyId);
    SetFString(params.data(), group, groupText);
    SetFString(params.data(), text, line);
    SetFString(params.data(), userName, emptyName);
    ue::g.ProcessEvent(widget, fn, params.data());
}
}  // namespace

void Print(const std::string& utf8) {
    hooks::RunOnGameThread([utf8] { PrintNow(utf8); });
}

namespace {
constexpr const char* kSendMessage = "/Game/BPChatSystem/Blueprints/Chat_System.Chat_System_C:Send Chat Message";

// Chat_System_C:Send Chat Message(Group, Message): "/command args" runs the console command.
int OnSendMessage(void*, PL_Object*, PL_Object* fn, void* params) {
    ue::PropInfo p;
    if (!params || !ue::FindProperty(reinterpret_cast<UObject*>(fn), "Message", p)) return 0;
    const auto* msg = reinterpret_cast<const ue::FString*>(static_cast<uint8_t*>(params) + p.offset);
    if (!msg->Data || msg->Num < 2 || msg->Data[0] != L'/') return 0;
    std::string line = Narrow(std::wstring(msg->Data + 1, static_cast<size_t>(msg->Num - 2)));
    while (!line.empty() && line.back() == ' ') line.pop_back();
    if (line.empty()) return 1;
    Log("> /%s (from the chat)", line.c_str());
    if (!console::Execute(line)) Print("Unknown command /" + line.substr(0, line.find(' ')) + ". Type /help for the list.");
    return 1;  // not sent to the chat
}

bool GameHasFocus() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// The "/" key: opens the chat input and types "/" into it (the key itself went to the game).
void SlashTick(void*, float) {
    static bool wasDown = false;
    const SHORT scan = VkKeyScanW(L'/');  // the key and Shift/Ctrl/Alt for "/" on this keyboard layout
    if (scan == -1) return;
    const int vk = scan & 0xFF, mods = (scan >> 8) & 0xFF;
    auto held = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };
    const bool down = held(vk) && held(VK_SHIFT) == ((mods & 1) != 0) && held(VK_CONTROL) == ((mods & 2) != 0) &&
                      held(VK_MENU) == ((mods & 4) != 0);
    const bool pressed = down && !wasDown;
    wasDown = down;
    if (!pressed || !GameHasFocus()) return;
    UObject* chat = FindChat();
    ue::PropInfo wp, ip;
    UObject* widget = chat && ue::FindProperty(chat, "Chat Widget", wp) ? ue::Read<UObject*>(chat, wp.offset) : nullptr;
    UObject* input = widget && ue::FindProperty(widget, "Chat Input", ip) ? ue::Read<UObject*>(widget, ip.offset) : nullptr;
    if (!input) return;
    if (UObject* has = ue::FindFunction(input, "HasKeyboardFocus")) {  // already typing: leave the "/" alone
        std::vector<uint8_t> b(static_cast<size_t>(ue::ParamsSize(has)) + 16, 0);
        ue::g.ProcessEvent(input, has, b.data());
        ue::PropInfo rv;
        if (ue::FindProperty(has, "ReturnValue", rv) && b[rv.offset]) return;
    }
    UObject* focus = ue::FindFunction(chat, "Set Keyboard Focus to Chat Input");
    if (!focus) return;
    std::vector<uint8_t> b(static_cast<size_t>(ue::ParamsSize(focus)) + 16, 0);
    ue::g.ProcessEvent(chat, focus, b.data());
    // the character goes to the now focused input with the next window message
    PostMessageW(GetForegroundWindow(), WM_CHAR, L'/', 0);
}
}  // namespace

void InstallSlashCommands() {
    if (hooks::AddFunctionHook(kSendMessage, OnSendMessage, nullptr, nullptr) != 0) Log("Chat commands: hook not added");
    hooks::AddTick(SlashTick, nullptr);
}
}  // namespace pl::chat
