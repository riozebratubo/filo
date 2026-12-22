// Phones, tablets, cameras and players: devices Windows reaches by MTP or PTP
//. Filo's own engine, not the shell's: each device
// is opened through Windows Portable Devices (the stock driver, so Explorer
// keeps it too), and spoken to in raw MTP operations through the driver's
// MTP extension commands -- a folder listed in one transaction
// (GetObjectPropList), files read and written in chunks that can be stopped
// between any two (GetPartialObject64, Android's edit-object writes).
//
// One thread a device: MTP does one transaction at a time, so every request
// goes through that thread's queue, by priority -- what a window waits for
// first, transfer chunks next, thumbnails last (and not while a transfer
// runs). A transfer is many chunk transactions, so a listing gets in between.
//
// What was listed is kept (until the device goes) and kept right by the
// device's events. No DIL here: callbacks come on the engine's threads.
//
// Paths: "::mtp\<device key>\<storage, 8 hex>\folder\file". Shown with the
// device's name for the first parts (display()).
#pragma once

#include "src/listing.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fx {
namespace mtp {

extern const wchar_t* const kRoot;   // L"::mtp"

// ---- paths ------------------------------------------------------------------------

// Whether `path` is a device's (a device, one of its storages, or under one).
bool is_mtp(const std::wstring& path);

struct Where
{
    std::wstring              device;          // its key
    uint32_t                  storage = 0;     // 0: the device itself (its storages)
    std::vector<std::wstring> parts;           // the folders under the storage, and the item
};
bool         split(const std::wstring& path, Where& out);
std::wstring path_of(const std::wstring& device, uint32_t storage = 0, const std::vector<std::wstring>& parts = {});

// The path a window opens for a device: its only storage, or the device (its storages).
std::wstring open_path(const std::wstring& device);
// The path as shown: "Pixel 8\DCIM", "Pixel 8\SD card\DCIM".
std::wstring display(const std::wstring& path);
// Its crumbs as shown, each with the path it goes to.
std::vector<std::pair<std::wstring, std::wstring>> crumbs(const std::wstring& path);
// The folder above: a storage's root goes to the device when it has several,
// else (and from the device) "" -- the caller's own place above all devices.
std::wstring up(const std::wstring& path);
// A typed path ("Pixel 8\DCIM") as a device path; "" when its first part
// is no device connected now.
std::wstring parse_display(const std::wstring& typed);
// A path the shell gives for a phone ("::{20D04FE0-...}\\\?\usb#...#{6ac27878-...}\SID-{10001,...}")
// as the device's own: the device, or its storage. "" when it is not one.
std::wstring from_shell(const std::wstring& shell_path);
// Whether a shell path is a phone's at all (from_shell() may not know it yet: still opening).
bool         is_shell_device(const std::wstring& shell_path);
// The last part as shown (the item's name; the storage's or the device's).
std::wstring leaf(const std::wstring& path);

// ---- devices ----------------------------------------------------------------------

enum class Kind { Phone, Camera, Player, Other };

struct Storage
{
    uint32_t     id = 0;
    std::wstring description;     // "Internal shared storage"
    uint64_t     capacity = 0, free = 0;
    bool         read_only = false;
};

struct Device
{
    std::wstring         key;           // what its paths use
    std::wstring         name;          // "Pixel 8" (two of one name are told apart)
    std::wstring         manufacturer, model;
    Kind                 kind = Kind::Other;
    bool                 ready = false;   // opened, and its storages known
    // Why it shows nothing: "Unlock the phone and pick File transfer", an error. "" when fine.
    std::wstring         note;
    std::vector<Storage> storages;
    bool                 partial_read = false, partial_write = false;   // what it can do in chunks
};

// Starts finding devices (and again whenever rescan() says so). `changed` is
// called (on an engine thread) when a device came, went, or its storages or
// state changed; `folder` when what a folder holds changed (an event of the
// device, or Filo's own operation): the folder's path.
void start(std::function<void()> changed, std::function<void(const std::wstring& folder)> folder);
// Devices may have come or gone (a WPD device interface arrived or left).
void rescan();
// Filo is ending: every device closed, its thread ended.
void shutdown();

// An item being replaced on a device is renamed "~name.filo-old" until the
// new one is whole. One a broken copy left so (the device unplugged, Filo
// killed) is remembered in `file` and settled the next time its folder is
// listed: put back under its name (a new one cut short deleted first), or
// deleted when the new one was whole. `alive`: whether another Filo process
// still runs (its items are left to it). `said`: a word for the windows on
// that folder (any thread). Called before start(); never called: remembered
// in memory only.
void keep_asides(const std::wstring& file, std::function<bool(unsigned long pid)> alive,
                 std::function<void(const std::wstring& folder, const std::wstring& text)> said);

// The devices now (a copy), in the order they came.
std::vector<Device> devices();
bool                device(const std::wstring& key, Device& out);
// Whether the device is connected at all (still opening counts).
bool                present(const std::wstring& key);
// The device a path is on, and the storage (0 for the device itself).
bool                device_of(const std::wstring& path, Device& out);

// ---- reading -----------------------------------------------------------------------

// What `path` holds, into `out` (emptied first). An item's path is the
// folder's joined with its name; only the devices' and a device's storages'
// listings have out.paths (a storage is named otherwise than its path).
// Kept from the last time unless `fresh`; a device or storage path lists its
// storages / the device's. Blocks: never on the frame thread. False when it
// could not (out.error: ERROR_PATH_NOT_FOUND, ERROR_NOT_READY (locked),
// ERROR_DEVICE_NOT_CONNECTED, ERROR_CANCELLED...).
bool list(const std::wstring& path, Listing& out, const std::atomic<bool>& cancel, bool fresh = false);
// The same only from what is kept: false when the folder was never listed.
bool cached(const std::wstring& path, Listing& out);

// One item: whether it is there, a folder, its size and date.
struct Info
{
    bool         dir = false;
    uint64_t     size = 0;
    int64_t      mtime = 0;           // FILETIME ticks, UTC; 0 not known
    std::wstring name;
};
bool stat(const std::wstring& path, Info& out, const std::atomic<bool>* cancel = nullptr);

// Everything under `path` (a folder), walked once and kept: `found` is called
// with each folder's entries as they come (rel = the folder under `path`, ""
// for itself). Later walks of the same storage take what is kept (no device
// round trip). False when cancelled or failed.
bool walk(const std::wstring& path, const std::atomic<bool>& cancel,
          const std::function<void(const std::wstring& rel, const Listing& entries)>& found);
// Whether everything under `path` is kept (a walk reached its end, and no
// change since needs a new one).
bool walked(const std::wstring& path);
// A folder's size from what is kept: false when not all under it is kept.
bool kept_size(const std::wstring& path, uint64_t& bytes);

// The device's own thumbnail of a picture or a video (a JPEG, usually), at
// the lowest priority and not while a transfer runs on the device. Empty when
// there is none.
std::vector<uint8_t> thumbnail(const std::wstring& path, const std::atomic<bool>* cancel = nullptr);

// ---- changing ------------------------------------------------------------------------

// What a long operation is told and asked: whether to go on (also where it
// waits while paused), and how far it got.
struct Control
{
    std::function<bool()>             keep_going;   // null: always
    std::function<void(uint64_t add)> progress;     // bytes moved since the last call
    // A folder of a copy that could not be listed (refused, as Android\data):
    // told here (its path), left out, and the copy goes on. Null: the copy
    // stops there with an error.
    std::function<void(const std::wstring& folder)> unread;
};

// Each blocks (a job's thread). `error` says what went wrong; `made` the new item's path.
bool make_folder(const std::wstring& dir, const std::wstring& name, std::wstring& made, std::wstring& error);
bool make_file(const std::wstring& dir, const std::wstring& name, std::wstring& made, std::wstring& error);
bool rename(const std::wstring& path, const std::wstring& name, std::wstring& made, std::wstring& error);
// For good (a folder with all in it).
bool remove(const std::wstring& path, std::wstring& error);

// A device file onto the PC (`dest` its whole path; replaced when there). A
// file cancelled or failed half-way is deleted. Its date is kept.
bool download(const std::wstring& src, const std::wstring& dest, Control& c, std::wstring& error);
// A PC file into a device folder, as `name` (an item of that name there is
// replaced). Half-way: deleted.
bool upload(const std::wstring& src, const std::wstring& dir, const std::wstring& name, Control& c, std::wstring& made,
            std::wstring& error);
// From one device item to a device folder: on the same device by the device
// itself (CopyObject / MoveObject) when it can, else through the PC in chunks.
bool copy_on(const std::wstring& src, const std::wstring& dir, const std::wstring& name, Control& c, std::wstring& made,
             std::wstring& error);
bool move_on(const std::wstring& src, const std::wstring& dir, const std::wstring& name, Control& c, std::wstring& made,
             std::wstring& error);
// Whether a move between those two is the device's own (no bytes moved).
bool same_storage(const std::wstring& a, const std::wstring& b);
// Whether move_on() from `src` into folder `dir` is the device's own move
// (one MoveObject, whatever the item holds): the same device, and it can.
// False: a folder is moved item by item (its caller walks it).
bool moves_itself(const std::wstring& src, const std::wstring& dir);

// A stream of a device file, read in chunks through the queue (virtual files
// handed to other apps): opened by path, read at any offset.
class Reader
{
public:
    virtual ~Reader() = default;
    virtual uint64_t size() const = 0;
    // Up to `n` bytes at `offset`; `got` 0 at the end. False on an error.
    virtual bool read(uint64_t offset, uint8_t* to, uint32_t n, uint32_t& got) = 0;
};
std::unique_ptr<Reader> open_reader(const std::wstring& path, std::wstring& error);

// ---- diagnostics ---------------------------------------------------------------------

// What a device says it can do: its operations, extension.
std::wstring describe(const std::wstring& key);

} // namespace mtp
} // namespace fx
