/* PumpkinLoader mod API (C ABI, stable across compilers).
 *
 * A C++ mod is a DLL in  PumpkinLoader\Mods\<ModName>\  next to a mod.json, exporting:
 *
 *     extern "C" __declspec(dllexport) int PL_ModInit(const PL_API* api, const char* modDir);
 *
 * Return 0 on success. PL_ModInit runs on the GAME THREAD, after the engine is ready.
 * All API functions must be called on the game thread (inside PL_ModInit, hooks or OnTick).
 */
#ifndef PUMPKINLOADER_H
#define PUMPKINLOADER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PL_API_VERSION 6 /* 2: ChatPrint  3: ReplaceTexture, AddConsoleCommand  4: LoadObject
                           5: ConstructObject, RegisterComponent  6: AddDataTableRow, WriteFString, ArrayAdd, GetHookParam */

typedef struct PL_Object PL_Object; /* any UObject (object, class, function, ...) */

/* Hook callback. self = object the function runs on, function = the UFunction,
 * params = the function's parameter block (use GetParamOffset to find fields).
 * In a "pre" hook, return 1 to SKIP the original function, 0 to let it run.
 * The return value of a "post" hook is ignored. */
typedef int (*PL_HookFn)(void* user, PL_Object* self, PL_Object* function, void* params);
typedef void (*PL_TickFn)(void* user, float deltaSeconds);
typedef void (*PL_CommandFn)(void* user, const char* args);

/* Describes one property (a field of an object, or a function parameter). */
typedef struct PL_PropertyInfo {
    int32_t offset;      /* byte offset inside the object / parameter block */
    int32_t elementSize; /* bytes per element */
    int32_t arrayDim;    /* 1 for normal fields */
    uint8_t boolMask;    /* BoolProperty: bit mask inside the byte at offset (0xFF for plain bool) */
    char type[48];       /* "IntProperty", "FloatProperty", "BoolProperty", "StrProperty", ... */
    PL_Object* property; /* the UProperty object itself */
} PL_PropertyInfo;

typedef struct PL_API {
    uint32_t size;    /* sizeof(PL_API) as built by the loader */
    uint32_t version; /* PL_API_VERSION of the loader */

    /* Logging: writes "[modName] message" to PumpkinLoader.log */
    void (*Log)(const char* modName, const char* message);

    /* Objects. Paths look like ObjectDump.txt: /Game/Blueprints/Furniture/Bed.Bed_C */
    PL_Object* (*FindObject)(const char* path);
    PL_Object* (*GetClass)(PL_Object* obj);
    int (*GetName)(PL_Object* obj, char* buf, int bufLen);     /* returns length, 0 on failure */
    int (*GetPathName)(PL_Object* obj, char* buf, int bufLen);
    int32_t (*ObjectCount)(void);
    PL_Object* (*ObjectAt)(int32_t index);

    /* Functions and parameters */
    PL_Object* (*FindFunction)(PL_Object* objOrClass, const char* name); /* searches the class chain */
    int (*GetParamsSize)(PL_Object* function);
    int (*GetParamOffset)(PL_Object* function, const char* paramName); /* -1 if not found */
    void (*CallFunction)(PL_Object* obj, PL_Object* function, void* params);

    /* Reads an Unreal FString (TArray<wchar_t>) as UTF-8. Returns length. */
    int (*ReadFString)(const void* fstring, char* buf, int bufLen);

    /* Hooks. functionPath like
     *   /Game/BPChatSystem/Blueprints/Chat_System.Chat_System_C:Send Chat Message Server
     * The hook attaches as soon as the function's Blueprint is loaded (may be later than init).
     * Catches every call of that function. Params are reliable for Blueprint functions;
     * for native (C++) functions only when called through ProcessEvent. Returns 0 on success. */
    int (*HookFunction)(const char* functionPath, PL_HookFn pre, PL_HookFn post, void* user);

    /* Every ProcessEvent call (engine events: BeginPlay, input events, RPCs, ...). Busy - keep it fast. */
    int (*HookProcessEvent)(PL_HookFn pre, PL_HookFn post, void* user);

    /* Called about every frame on the game thread. */
    int (*OnTick)(PL_TickFn fn, void* user);

    /* Property lookup on an object (searches its class chain), a class, a struct or a function
     * (its parameters). Returns 0 and fills *out, or -1 if not found. */
    int (*GetPropertyInfo)(PL_Object* objClassOrFunction, const char* name, PL_PropertyInfo* out);

    /* Reads an FName (8 bytes: index, number) as text. Returns length. */
    int (*ReadFName)(const void* fname, char* buf, int bufLen);

    /* ---- version 2 (check api->version >= 2 before use) ---- */

    /* Shows a line of text in the game's chat window (UTF-8). Queued: it appears on the next
     * game tick, so a reply sent from a chat hook shows after the player's own message.
     * Needs a loaded save (the chat exists in the world). */
    void (*ChatPrint)(const char* text);

    /* ---- version 3 ---- */

    /* Draws pngFile (full path, UTF-8) instead of the texture at texturePath, e.g.
     *   /Game/Textures/Icons/Crops/Potato.Potato
     * Any PNG size; applies whenever that texture is loaded. Same as a content.json
     * ReplaceTexture change. Returns 0 on success, -1 if the PNG can't be read. */
    int (*ReplaceTexture)(const char* modName, const char* texturePath, const char* pngFile);

    /* Adds a command to the PumpkinLoader console window. args = text after the name.
     * Runs on the game thread. Returns 0, or -1 if the name is already taken. */
    int (*AddConsoleCommand)(const char* modName, const char* name, const char* help, PL_CommandFn fn, void* user);

    /* ---- version 4 ---- */

    /* Finds an object, loading it from the game's files if it isn't loaded yet (textures, fonts,
     * data tables), e.g. /Game/Textures/Quest_Book/Quest_Book_Window.Quest_Book_Window
     * Game thread only (hooks, ticks, commands). Returns null if it doesn't exist. */
    PL_Object* (*LoadObject)(const char* path);

    /* ---- version 5 ---- */

    /* Creates a new object of class cls inside outer (NewObject). name may be null for a unique
     * automatic name. For a component, pass the actor as outer, then RegisterComponent it.
     * Game thread only. Returns null on failure. */
    PL_Object* (*ConstructObject)(PL_Object* cls, PL_Object* outer, const char* name);

    /* Registers a component created with ConstructObject with its actor's world, so it is drawn,
     * collides and ticks (UActorComponent::RegisterComponent). Returns 0 on success. */
    int (*RegisterComponent)(PL_Object* component);

    /* ---- version 6 ---- */

    /* Adds a row to a data table (a UDataTable such as
     *   /Game/Blueprints/Data_Tables/Inventory_Items_Data.Inventory_Items_Data )
     * and returns its memory: zero-filled, sized for the table's row struct. Fill the fields with
     * GetPropertyInfo on the row struct (strings with WriteFString). If the row already exists,
     * returns the existing row unchanged. Game thread only. Returns null on failure. */
    void* (*AddDataTableRow)(PL_Object* table, const char* rowName);

    /* Sets an Unreal FString (in a row, an object field or a parameter block) to text (UTF-8),
     * using the game's own memory, so the game can keep and free it. Returns 0 on success. */
    int (*WriteFString)(void* fstring, const char* text);

    /* Appends count zero-filled elements to an Unreal TArray (data pointer, int num, int max),
     * using the game's memory. elementSize = bytes per element (8 for an object pointer or FName).
     * Returns a pointer to the first new element, or null on failure. Game thread only. */
    void* (*ArrayAdd)(void* tarray, int elementSize, int count);

    /* Only inside a hook callback: the real storage of the running function's parameter `name`.
     * A Blueprint reference / out parameter (an output such as an array a function fills) lives in
     * the caller's variable, not in the hook's params block: read or change it here (in a post hook
     * to change a function's output, in a pre hook to change a by-reference input). Other
     * parameters give the same address as params + GetParamOffset. NULL outside a hook. */
    void* (*GetHookParam)(const char* name);
} PL_API;

typedef int (*PL_ModInitFn)(const PL_API* api, const char* modDir);

#ifdef __cplusplus
}
#endif
#endif
