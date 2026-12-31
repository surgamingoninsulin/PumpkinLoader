// Visual editor for a mod's .ini / .json settings file: checkboxes, key pickers, number and text
// fields instead of raw text. Saving only replaces the edited values in the file, so comments,
// order and spacing stay exactly as the mod maker wrote them.
#pragma once
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

// One row of the form: a heading, a value, or a "+ Add" row at the end of a group / list.
struct CfgField {
    enum Kind { Header, Bool, Key, Number, Text, List, ReadOnly, Add } kind = Text;
    std::wstring label;  // key name, or the section name for Header
    std::wstring desc;   // comment lines above it (shown above the row)
    std::wstring hint;   // comment at the end of its line (shown next to the control)
    std::wstring value;  // value as shown (Bool: "1"/"0", Key: the virtual-key code)
    size_t b = 0, e = 0; // bytes of the value in the file, replaced on save
    std::string yes = "true", no = "false";  // Bool: how this file writes on / off
    bool json = false, listOfStrings = true;
    int depth = 0;       // indent level (groups inside groups)
    // JSON structure, for removing this entry and for "+ Add" rows
    static constexpr size_t npos = (size_t)-1;
    size_t ms = 0, me = 0;    // the whole entry ("name": value, or a list item)
    size_t pco = npos;        // the { or [ around it
    bool removable = false;
    bool addToArray = false;  // Add row of a list of groups (adds a copy of the last item)
    size_t co = 0, cc = 0;    // Add row: its group's { and } (or [ and ])
    size_t lastMs = npos, lastMe = npos;  // Add row: the group's last entry
    size_t cloneB = npos, cloneE = npos;  // Add row: value of the group's last sub-group (to copy)
    std::wstring cloneName;
    std::vector<std::wstring> keys;       // Add row: names already in the group
    HWND ctl = nullptr, lbl = nullptr, hintW = nullptr, descW = nullptr, rm = nullptr;
};

// Reads a settings file into fields and writes edited fields back into its text.
class ConfigDoc {
public:
    bool Parse(const std::string& text, bool json, std::wstring& err);
    // The file's text with every field's current value put in. False + err if a value is not valid.
    bool Compose(std::string& out, std::wstring& err, size_t& badField) const;
    // JSON only. Change the text and read it again (field k = an Add row / a removable row).
    // type: 0 text, 1 number, 2 on/off, 3 list, 4 group, 5 copy of the group's last sub-group.
    bool AddSetting(size_t k, const std::wstring& name, int type, std::wstring& err);
    bool AddItem(size_t k, std::wstring& err);
    bool Remove(size_t k, std::wstring& err);

    std::vector<CfgField> fields;
    std::wstring intro;  // comment block at the top of the file
    std::string text;    // the file as loaded (without a UTF-8 BOM)
    bool json = false;

private:
    bool ParseIni();
    bool ParseJson(std::wstring& err);
    bool Insert(const CfgField& addRow, const std::string& entry, std::wstring& err);
    std::string NewLine() const;
};

// The scrollable form: a child window that holds one Windows control per field.
class SettingsForm {
public:
    bool Create(HWND parent, HINSTANCE inst);
    void SetBounds(const RECT& r, float scale);  // in parent client pixels
    void Show(bool on);
    bool Load(const std::wstring& path, std::wstring& err);
    bool Save(std::wstring& err);  // writes path.bak first
    void SetLocked(bool locked);   // read only while the game runs
    bool Dirty() const { return dirty_; }
    void Scroll(int wheelDelta);
    HWND Hwnd() const { return hwnd_; }

    std::function<void()> onChange;  // a value was edited

private:
    static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK KeyButtonProc(HWND h, UINT m, WPARAM wp, LPARAM lp);
    LRESULT Handle(UINT m, WPARAM wp, LPARAM lp);
    void Clear();
    void Build();
    void Layout();
    void MakeFonts();
    void ReadControls();
    void Changed();
    void SetKey(size_t i, int vk);
    bool Mutate(const std::function<bool(std::wstring& err)>& op);  // commit typed values, change structure, rebuild
    void ClickAdd(size_t i);
    void FinishAdd();
    void ClickRemove(size_t i);
    void StopCapture(bool keep);
    int TextHeight(const std::wstring& s, HFONT f, int width) const;

    HWND hwnd_ = nullptr;
    HINSTANCE inst_ = nullptr;
    std::wstring path_;
    ConfigDoc doc_;
    HWND introW_ = nullptr;
    HFONT font_ = nullptr, small_ = nullptr, head_ = nullptr, sub_ = nullptr;
    int adding_ = -1;  // Add row showing its name / type fields
    HWND addName_ = nullptr, addType_ = nullptr, addOk_ = nullptr, addCancel_ = nullptr;
    HBRUSH bg_ = nullptr, edit_ = nullptr, ro_ = nullptr;
    float scale_ = 1.f, fontScale_ = 0.f;
    int scroll_ = 0, contentH_ = 0;
    bool dirty_ = false, loading_ = false, locked_ = false, bom_ = false, inLayout_ = false;
    int capture_ = -1;  // Key field waiting for a key press
};

// "V", "Left Alt", "F6", "Right mouse"... for a Windows virtual-key code (0 = "Off").
std::wstring VkName(int vk);
