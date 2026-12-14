#include "loader.h"

namespace mw2 {
namespace {

class PlaceholderLoader final : public ILoader {
public:
    const char* Name() const override { return "placeholder"; }

    bool Prepare(const LoaderContext& ctx) override {
        std::error_code ec;
        fs::path exe = ctx.gameDir / L"iw4mp.exe";
        bool found = !ctx.gameDir.empty() && fs::exists(exe, ec);
        AppendLog(ctx.logFile, "[loader:placeholder] zou controleren: " + ToUtf8(exe.wstring()) +
                                   (found ? " (gevonden)" : " (niet gevonden)"));
        AppendLog(ctx.logFile, "[loader:placeholder] zou SHA-256 van iw4mp.exe vergelijken met twofly.json");
        return true;  // placeholder faalt nooit
    }

    bool Launch(const LoaderContext& ctx) override {
        AppendLog(ctx.logFile, "[loader:placeholder] zou iw4mp.exe starten met mw2mod.dll uit " +
                                   ToUtf8(ctx.modDir.wstring()) + " (niet uitgevoerd: nog geen loadmethode)");
        return true;
    }
};

}  // namespace

std::unique_ptr<ILoader> CreatePlaceholderLoader() { return std::make_unique<PlaceholderLoader>(); }

}  // namespace mw2
