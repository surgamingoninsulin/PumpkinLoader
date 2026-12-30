// In-game chat output through the game's own chat Blueprints (BPChatSystem).
// Found with the function tracer: Send Chat Message -> Send Chat Message Server ->
// Chat_System_C:Push Item -> Chat_MainWidget_C:Push Item (draws the line).
#include "chat.h"

#include <windows.h>

#include <cstring>
#include <vector>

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
}  // namespace pl::chat
