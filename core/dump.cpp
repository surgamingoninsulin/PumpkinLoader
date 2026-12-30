#include "dump.h"

#include <cstdio>
#include <map>

#include "engine.h"
#include "log.h"

namespace pl {
void DumpObjects(const std::wstring& dir) {
    std::wstring path = dir + L"\\ObjectDump.txt";
    FILE* f = _wfopen(path.c_str(), L"w");
    if (!f) {
        Log("ERROR: cannot write ObjectDump.txt");
        return;
    }
    std::map<std::string, int> perClass;
    const int32_t n = ue::ObjectCount();
    int written = 0;
    for (int32_t i = 0; i < n; ++i) {
        ue::UObject* o = ue::ObjectAt(i);
        if (!o) continue;
        std::string cls = ue::ClassName(o);
        fprintf(f, "%d | %s | %s\n", i, cls.c_str(), ue::PathName(o).c_str());
        ++perClass[cls];
        ++written;
    }
    fclose(f);
    Log("Object dump: %d of %d slots written to ObjectDump.txt", written, n);
    for (const char* c : {"Class", "BlueprintGeneratedClass", "Texture2D", "Material", "MaterialInstanceConstant",
                          "StaticMesh", "DataTable", "Function"}) {
        auto it = perClass.find(c);
        Log("  %-26s %d", c, it == perClass.end() ? 0 : it->second);
    }
}
}  // namespace pl
