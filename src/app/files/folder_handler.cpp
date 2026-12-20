// SPDX-License-Identifier: GPL-3.0-or-later
#include "folder_handler.h"

#include <QCoreApplication>
#include <QDir>
#include <QJSEngine>

#include <shlobj.h>

#include <optional>
#include <string>

namespace sexton::files {

namespace {

constexpr const wchar_t* kClasses[] = {L"Directory", L"Drive"};
constexpr wchar_t kUserClasses[] = L"Software\\Classes";

// Kept in the verb key: what the class's shell key looked like before, so
// unregister leaves HKCU as it found it.
constexpr wchar_t kHadDefault[] = L"SextonHadDefault";
constexpr wchar_t kPreviousDefault[] = L"SextonPreviousDefault";
constexpr wchar_t kCreatedClass[] = L"SextonCreatedClassKey";
constexpr wchar_t kCreatedShell[] = L"SextonCreatedShellKey";

class Key {
public:
    Key() = default;
    explicit Key(HKEY h) : h_(h) {}
    ~Key()
    {
        if (h_) {
            RegCloseKey(h_);
        }
    }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    HKEY* put() { return &h_; }
    [[nodiscard]] HKEY get() const { return h_; }
    explicit operator bool() const { return h_ != nullptr; }

private:
    HKEY h_ = nullptr;
};

bool Open(HKEY parent, const std::wstring& path, Key& out, REGSAM access = KEY_READ | KEY_WRITE)
{
    return RegOpenKeyExW(parent, path.c_str(), 0, access, out.put()) == ERROR_SUCCESS;
}

bool Create(HKEY parent, const std::wstring& path, Key& out)
{
    return RegCreateKeyExW(parent, path.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, out.put(), nullptr)
        == ERROR_SUCCESS;
}

std::optional<std::wstring> ReadString(HKEY key, const wchar_t* name)
{
    DWORD type = 0;
    DWORD size = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS
        || (type != REG_SZ && type != REG_EXPAND_SZ)) {
        return std::nullopt;
    }
    std::wstring value(size / sizeof(wchar_t) + 1, L'\0');
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(value.data()), &size) != ERROR_SUCCESS) {
        return std::nullopt;
    }
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

bool WriteString(HKEY key, const wchar_t* name, const std::wstring& value)
{
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)))
        == ERROR_SUCCESS;
}

bool WriteDword(HKEY key, const wchar_t* name, DWORD value)
{
    return RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value))
        == ERROR_SUCCESS;
}

DWORD ReadDword(HKEY key, const wchar_t* name)
{
    DWORD value = 0;
    DWORD size = sizeof(value);
    DWORD type = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS
        || type != REG_DWORD) {
        return 0;
    }
    return value;
}

bool IsEmptyKey(HKEY parent, const std::wstring& path)
{
    Key key;
    if (!Open(parent, path, key, KEY_READ)) {
        return false;
    }
    DWORD subkeys = 0;
    DWORD values = 0;
    if (RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr,
                         nullptr, nullptr)
        != ERROR_SUCCESS) {
        return false;
    }
    return subkeys == 0 && values == 0;
}

// The root everything is written under; `owned` closes it afterwards.
HKEY Root(HKEY classes, Key& owned)
{
    if (classes) {
        return classes;
    }
    if (!Create(HKEY_CURRENT_USER, kUserClasses, owned)) {
        return nullptr;
    }
    return owned.get();
}

void Announce(HKEY classes)
{
    if (!classes) {
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
}

}  // namespace

QString FolderHandlerCommand(const QString& exePath)
{
    return QStringLiteral("\"%1\" --open \"%2\"").arg(QDir::toNativeSeparators(exePath), QStringLiteral("%1"));
}

bool RegisterFolderHandler(const QString& exePath, HKEY classes)
{
    if (exePath.isEmpty()) {
        return false;
    }
    Key owned;
    const HKEY root = Root(classes, owned);
    if (!root) {
        return false;
    }
    const std::wstring verb = kFolderVerb;
    const std::wstring command = FolderHandlerCommand(exePath).toStdWString();
    const std::wstring exe = QDir::toNativeSeparators(exePath).toStdWString();
    bool ok = true;
    for (const wchar_t* cls : kClasses) {
        const std::wstring class_path = cls;
        const std::wstring shell_path = class_path + L"\\shell";
        Key probe;
        const bool had_class = Open(root, class_path, probe, KEY_READ);
        Key probe_shell;
        const bool had_shell = Open(root, shell_path, probe_shell, KEY_READ);

        Key shell;
        Key verb_key;
        if (!Create(root, shell_path, shell) || !Create(shell.get(), verb, verb_key)) {
            ok = false;
            continue;
        }
        // Remember the state before the first registration only; registering
        // again (a new exe path after an update) must not record our own
        // default as the one to restore.
        if (RegQueryValueExW(verb_key.get(), kHadDefault, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) {
            const std::optional<std::wstring> previous = ReadString(shell.get(), nullptr);
            const bool had_default = previous.has_value() && *previous != verb;
            WriteDword(verb_key.get(), kHadDefault, had_default ? 1 : 0);
            if (had_default) {
                WriteString(verb_key.get(), kPreviousDefault, *previous);
            }
            WriteDword(verb_key.get(), kCreatedClass, had_class ? 0 : 1);
            WriteDword(verb_key.get(), kCreatedShell, had_shell ? 0 : 1);
        }
        ok = WriteString(verb_key.get(), L"MUIVerb", L"Open in Files") && ok;
        // Files' own icon, resource 101 in sexton.exe.
        ok = WriteString(verb_key.get(), L"Icon", L"\"" + exe + L"\",-101") && ok;
        Key command_key;
        ok = Create(verb_key.get(), L"command", command_key) && WriteString(command_key.get(), nullptr, command) && ok;
        ok = WriteString(shell.get(), nullptr, verb) && ok;
    }
    Announce(classes);
    return ok && IsFolderHandlerRegistered(classes);
}

bool UnregisterFolderHandler(HKEY classes)
{
    Key owned;
    const HKEY root = Root(classes, owned);
    if (!root) {
        return false;
    }
    const std::wstring verb = kFolderVerb;
    for (const wchar_t* cls : kClasses) {
        const std::wstring class_path = cls;
        const std::wstring shell_path = class_path + L"\\shell";
        bool created_class = false;
        bool created_shell = false;
        {
            Key shell;
            if (!Open(root, shell_path, shell)) {
                continue;
            }
            bool had_default = false;
            std::optional<std::wstring> previous;
            Key verb_key;
            if (Open(shell.get(), verb, verb_key, KEY_READ)) {
                had_default = ReadDword(verb_key.get(), kHadDefault) != 0;
                previous = ReadString(verb_key.get(), kPreviousDefault);
                created_class = ReadDword(verb_key.get(), kCreatedClass) != 0;
                created_shell = ReadDword(verb_key.get(), kCreatedShell) != 0;
            }
            // Only a default that is still ours is put back: if something
            // else took the class since, it is left as that program set it.
            const std::optional<std::wstring> current = ReadString(shell.get(), nullptr);
            if (current && *current == verb) {
                if (had_default && previous) {
                    WriteString(shell.get(), nullptr, *previous);
                } else {
                    RegDeleteValueW(shell.get(), nullptr);
                }
            }
            RegDeleteTreeW(shell.get(), verb.c_str());
        }
        if (created_shell && IsEmptyKey(root, shell_path)) {
            RegDeleteKeyW(root, shell_path.c_str());
        }
        if (created_class && IsEmptyKey(root, class_path)) {
            RegDeleteKeyW(root, class_path.c_str());
        }
    }
    Announce(classes);
    return !IsFolderHandlerRegistered(classes);
}

bool IsFolderHandlerRegistered(HKEY classes)
{
    Key owned;
    const HKEY root = classes ? classes : (Open(HKEY_CURRENT_USER, kUserClasses, owned, KEY_READ) ? owned.get() : nullptr);
    if (!root) {
        return false;
    }
    for (const wchar_t* cls : kClasses) {
        Key shell;
        if (!Open(root, std::wstring(cls) + L"\\shell", shell, KEY_READ)) {
            return false;
        }
        const std::optional<std::wstring> current = ReadString(shell.get(), nullptr);
        if (!current || *current != kFolderVerb) {
            return false;
        }
        Key command;
        if (!Open(shell.get(), std::wstring(kFolderVerb) + L"\\command", command, KEY_READ)) {
            return false;
        }
        const std::optional<std::wstring> line = ReadString(command.get(), nullptr);
        if (!line || line->empty()) {
            return false;
        }
    }
    return true;
}

FolderHandler::FolderHandler(QObject* parent) : QObject(parent) {}

FolderHandler* FolderHandler::instance()
{
    static FolderHandler* handler = new FolderHandler(nullptr);
    return handler;
}

FolderHandler* FolderHandler::create(QQmlEngine*, QJSEngine*)
{
    FolderHandler* h = instance();
    QJSEngine::setObjectOwnership(h, QJSEngine::CppOwnership);
    return h;
}

bool FolderHandler::registered() const
{
    return IsFolderHandlerRegistered();
}

bool FolderHandler::setRegistered(bool on)
{
    const bool ok = on ? RegisterFolderHandler(QCoreApplication::applicationFilePath())
                       : UnregisterFolderHandler();
    Q_EMIT registeredChanged();
    return ok;
}

}  // namespace sexton::files
