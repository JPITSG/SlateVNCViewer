#pragma once
#include "shell.hpp"
#include "store.hpp"
#include "socket.hpp"
#include "update_ui.hpp"

namespace slate {
// The main window with the saved connections.
class Manager final : public Shell, update::Host {
    enum {
        AppUpdates = FirstId,
        ListenButton,
        HelpButton,
        ThemeButton,
        ScrollUp,
        ScrollDown,
        NewButton,
        ImportButton,
        DeleteButton,
        AddressField,
        NameField,
        UserField,
        PasswordField,
        RevealPassword,
        GatewayField,
        FilterField,
        EncryptionButton,
        QualityButton,
        Remember,
        ViewOnly,
        Shared,
        Clipboard,
        FullScreen,
        SystemKeys,
        Follow,
        Reconnect,
        EveryDisplay,
        CopyLog,
        ClearLog,
        SaveButton,
        ConnectButton,
        Row = 1000,          // Selects a connection.
        RowConnect = 1 << 20 // Opens it.
    };
    std::vector<Profile> all;
    std::vector<int> shown; // Those that match the filter.
    Profile draft;          // What the fields show.
    int firstRow{}, maxRows = 3, logOffset{}, wheel{};
    bool changes{}, revealed{}, remember{}, loading{}, failed{};
    Text hint;
    std::jthread listener;
    int listening{}, held{}; // The port, or 0.
    update::Dialog updates{*this};
    bool locked{}; // The Windows session.

    void paint(Draw&) override;
    void action(int id) override;
    void edited(int id) override;
    void enter() override;
    void escape() override {}
    bool translate(MSG&) override;
    LRESULT handle(UINT, WPARAM, LPARAM) override;
    SIZE smallest() const override { return {930, 640}; }
    bool connected() const override;
    bool quiet() const override;
    void hold(bool on) override;
    void restart() override;

    void paintTable(Draw&, int bottom);
    void paintConnection(Draw&, const Rect&);
    void paintSession(Draw&, const Rect&);
    void paintActivity(Draw&, const Rect&);
    void message(const Text&, bool error = false);
    void filter();
    bool listed() const; // Whether the list shows what the fields show.
    void reload();
    void edit(const Profile&);
    void select(int by);
    void showRow();
    bool collect(); // Reads the fields. Explains what is wrong if it returns false.
    bool store();
    void connect(Profile);
    void remove();
    const Profile* behind(int id) const;
    void rowMenu(Profile, POINT);
    void encryptionMenu();
    void qualityMenu();
    void import();
    void help();
    void reveals(bool);

  public:
    bool open(bool restored = false); // Whether an update failed and brought this version back.
    bool updating() const { return updates.installing(); }
    void load(const Text& file); // A .vnc file from another viewer.
    void listen(int port);       // For servers that connect to this PC, or 0 to stop.
    void refresh();
    ~Manager() override { listen(0); }
};
bool readFile(const Text& path, Profile&, Credentials&);
} // namespace slate
