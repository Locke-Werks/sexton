// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The wire format between Sexton Files and sexton-shellhost.exe.
//
// Plain C++ with no Qt and no Windows headers, because it is compiled into
// both sides: the library, which is /MD and links Qt, and the helper, which is
// static CRT and Win32 only so a broken Qt install cannot stop it starting.
// Strings are std::wstring because both ends are Windows, where wchar_t is a
// UTF-16 code unit.
//
// A frame is a 12 byte header followed by a payload:
//
//   u32 length    bytes that follow this field (8 + payload size)
//   u32 id        request id, echoed in the reply
//   u16 op        Op
//   u16 flags     kReply on replies
//
// then the payload, whose layout is per op. Integers are little endian;
// strings are a u32 count of UTF-16 code units followed by the units.
// Every read is bounds checked, and a frame that does not parse to exactly
// its length is rejected whole.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sexton::files::wire {

inline constexpr std::uint32_t kVersion = 1;

// Larger than any legitimate reply (a 1024px thumbnail is 4 MB) and small
// enough that a corrupt length cannot make either side allocate gigabytes.
inline constexpr std::uint32_t kMaxFrame = 32u * 1024u * 1024u;
inline constexpr std::size_t kHeaderSize = 12;
inline constexpr std::uint16_t kReply = 0x0001;

// Menus nest submenus; anything deeper than this is a hostile or broken
// handler, not a real menu.
inline constexpr int kMaxMenuDepth = 8;
inline constexpr std::uint32_t kMaxMenuItems = 4096;
inline constexpr std::uint32_t kMaxPaths = 16384;
inline constexpr std::uint32_t kMaxImageSide = 2048;

enum class Op : std::uint16_t {
    Hello = 1,           // -> HelloReply
    Image = 2,           // ImageRequest -> ImageReply
    Menu = 3,            // MenuRequest -> MenuReply
    InvokeMenu = 4,      // InvokeMenuRequest -> status only
    ReleaseMenu = 5,     // u64 token -> status only
    OpenWithList = 6,    // PathsRequest (one path) -> OpenWithReply
    OpenWithInvoke = 7,  // OpenWithInvokeRequest -> status only
    OpenWithDialog = 8,  // PathsRequest (one path) -> status only
    Properties = 9,      // PathsRequest -> status only
    Execute = 10,        // ExecuteRequest -> status only
    InvokeVerb = 11,     // VerbRequest -> status only
    DropInto = 12,       // DropRequest -> status only
};

[[nodiscard]] bool IsKnownOp(std::uint16_t op);

struct Header {
    std::uint32_t length = 0;
    std::uint32_t id = 0;
    Op op = Op::Hello;
    std::uint16_t flags = 0;
};

class Writer {
public:
    void u8(std::uint8_t v);
    void u16(std::uint16_t v);
    void u32(std::uint32_t v);
    void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
    void u64(std::uint64_t v);
    void str(const std::wstring& s);
    void bytes(const std::vector<std::uint8_t>& b);

    [[nodiscard]] const std::vector<std::uint8_t>& data() const { return buf_; }
    std::vector<std::uint8_t> take() { return std::move(buf_); }

private:
    std::vector<std::uint8_t> buf_;
};

class Reader {
public:
    Reader(const std::uint8_t* data, std::size_t size) : p_(data), end_(data + size) {}
    explicit Reader(const std::vector<std::uint8_t>& v) : Reader(v.data(), v.size()) {}

    bool u8(std::uint8_t& v);
    bool u16(std::uint16_t& v);
    bool u32(std::uint32_t& v);
    bool i32(std::int32_t& v);
    bool u64(std::uint64_t& v);
    // Refuses a string longer than max_units before allocating for it.
    bool str(std::wstring& s, std::uint32_t max_units = 32768);
    bool bytes(std::vector<std::uint8_t>& b, std::uint32_t max_size = kMaxFrame);

    [[nodiscard]] bool atEnd() const { return p_ == end_; }
    [[nodiscard]] std::size_t remaining() const { return static_cast<std::size_t>(end_ - p_); }

private:
    const std::uint8_t* p_;
    const std::uint8_t* end_;
};

// Header plus payload, ready to write to the pipe.
[[nodiscard]] std::vector<std::uint8_t> Frame(std::uint32_t id, Op op, std::uint16_t flags,
                                              const std::vector<std::uint8_t>& payload);

// Parses the fixed header from the first kHeaderSize bytes. Fails on an
// unknown op or a length outside 8..kMaxFrame.
[[nodiscard]] bool ParseHeader(const std::uint8_t* data, std::size_t size, Header& out);

// ---------------------------------------------------------------------------
// Payloads. Each has Write (append to a Writer) and Read (from a Reader, false
// on any malformation). Replies start with an i32 HRESULT; the typed part
// follows only when it is a success code.
// ---------------------------------------------------------------------------

struct HelloReply {
    std::uint32_t version = kVersion;
    std::uint32_t pid = 0;
    void write(Writer& w) const;
    bool read(Reader& r);
};

enum ImageFlags : std::uint32_t {
    kImageIconOnly = 0x1,       // never a thumbnail
    kImageThumbnailOnly = 0x2,  // fail rather than fall back to the icon
    kImageTypeIcon = 0x4,       // path is only an extension (".txt") or "folder"
    kImageInCacheOnly = 0x8,    // cheap: only a thumbnail already in the cache
};

struct ImageRequest {
    std::wstring path;
    std::uint32_t size = 32;
    std::uint32_t flags = 0;
    void write(Writer& w) const;
    bool read(Reader& r);
};

// Top-down, 32 bits per pixel, premultiplied BGRA (QImage's
// Format_ARGB32_Premultiplied in memory).
struct Pixels {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> bgra;
    [[nodiscard]] bool valid() const
    {
        return width > 0 && height > 0 && bgra.size() == std::size_t{width} * height * 4;
    }
    bool operator==(const Pixels&) const = default;
    void write(Writer& w) const;
    bool read(Reader& r);
};

struct ImageReply {
    Pixels pixels;
    void write(Writer& w) const { pixels.write(w); }
    bool read(Reader& r) { return pixels.read(r) && pixels.valid(); }
};

struct PathsRequest {
    std::vector<std::wstring> paths;
    void write(Writer& w) const;
    bool read(Reader& r);
};

enum MenuRequestFlags : std::uint32_t {
    kMenuBackground = 0x1,  // the folder's own menu (empty space), paths[0] is the folder
    kMenuExtended = 0x2,    // Shift was held: include extended verbs
};

struct MenuRequest {
    std::vector<std::wstring> paths;
    std::uint32_t flags = 0;
    void write(Writer& w) const;
    bool read(Reader& r);
};

enum MenuItemFlags : std::uint32_t {
    kItemSeparator = 0x1,
    kItemDisabled = 0x2,
    kItemChecked = 0x4,
    kItemDefault = 0x8,
    kItemRadio = 0x10,
};

struct MenuItem {
    std::uint32_t id = 0;  // pass back in InvokeMenu; 0 for separators and submenus
    std::uint32_t flags = 0;
    std::wstring text;   // with the & mnemonic marker left in
    std::wstring verb;   // canonical verb ("open", "delete") when the handler gives one
    Pixels icon;           // empty when the item has no bitmap
    std::vector<MenuItem> children;
    bool operator==(const MenuItem&) const = default;
    void write(Writer& w) const;
    bool read(Reader& r, int depth);
};

struct MenuReply {
    std::uint64_t token = 0;  // names the menu for InvokeMenu and ReleaseMenu
    std::vector<MenuItem> items;
    void write(Writer& w) const;
    bool read(Reader& r);
};

struct InvokeMenuRequest {
    std::uint64_t token = 0;
    std::uint32_t id = 0;
    std::int32_t x = 0;  // screen point the menu was opened at, for handlers that place UI
    std::int32_t y = 0;
    void write(Writer& w) const;
    bool read(Reader& r);
};

struct OpenWithHandler {
    std::uint32_t index = 0;
    std::wstring name;      // what the user sees
    std::wstring id;        // the handler's program id or path, stable across calls
    bool recommended = false;
    Pixels icon;
    bool operator==(const OpenWithHandler&) const = default;
};

struct OpenWithReply {
    std::uint64_t token = 0;
    std::vector<OpenWithHandler> handlers;
    void write(Writer& w) const;
    bool read(Reader& r);
};

struct OpenWithInvokeRequest {
    std::uint64_t token = 0;
    std::uint32_t index = 0;
    std::vector<std::wstring> paths;
    void write(Writer& w) const;
    bool read(Reader& r);
};

struct ExecuteRequest {
    std::wstring path;
    std::wstring verb;  // empty: the default verb
    void write(Writer& w) const;
    bool read(Reader& r);
};

// A context menu verb run on items without showing the menu: "pintohome",
// "unpinfromhome", anything a handler registers by name. The items share a
// parent, as for MenuRequest.
struct VerbRequest {
    std::vector<std::wstring> paths;
    std::wstring verb;
    void write(Writer& w) const;
    bool read(Reader& r);
};

// A drop Files cannot carry out itself (into a zip, onto a phone, of items
// with no path), carried out by the target folder's own IDropTarget in the
// helper. The data is the paths or, for items with no path, the Shell
// IDList Array (a CIDA) as the source offered it; `effect` is the one
// DROPEFFECT Files decided.
struct DropRequest {
    std::wstring target;              // parsing name of the folder or item dropped on
    std::uint32_t effect = 0;
    std::vector<std::wstring> paths;
    std::vector<std::uint8_t> idList;  // a CIDA, when there are no paths
    void write(Writer& w) const;
    bool read(Reader& r);
};
inline constexpr std::uint32_t kMaxIdListBytes = 4u * 1024u * 1024u;

// A decoded reply: the status, and the payload after it for typed parsing.
struct Reply {
    std::uint32_t id = 0;
    Op op = Op::Hello;
    std::int32_t status = 0;  // HRESULT
    std::vector<std::uint8_t> payload;  // after the status
    [[nodiscard]] bool ok() const { return status >= 0; }
};

// Splits a reply frame's payload into status and rest.
[[nodiscard]] bool ParseReply(const Header& h, const std::uint8_t* payload, std::size_t size,
                              Reply& out);

// A reply frame: status then the typed body, if any.
[[nodiscard]] std::vector<std::uint8_t> ReplyFrame(std::uint32_t id, Op op, std::int32_t status,
                                                   const std::vector<std::uint8_t>& body);

// Status codes of our own, in the customer HRESULT range so they cannot
// collide with anything a shell extension returns.
inline constexpr std::int32_t kHostGone = static_cast<std::int32_t>(0xA0CC0001u);
inline constexpr std::int32_t kTimedOut = static_cast<std::int32_t>(0xA0CC0002u);
inline constexpr std::int32_t kBadRequest = static_cast<std::int32_t>(0xA0CC0003u);
inline constexpr std::int32_t kUnknownToken = static_cast<std::int32_t>(0xA0CC0004u);

// Pipe names are \\.\pipe\sexton-shellhost-<32 lowercase hex>. The helper
// refuses any other form, so a crafted command line cannot point it at a
// pipe someone else owns.
[[nodiscard]] bool IsValidPipeName(const std::wstring& name);
inline constexpr wchar_t kPipePrefix[] = L"\\\\.\\pipe\\sexton-shellhost-";

}  // namespace sexton::files::wire
