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

extern const fx::Char* const kRoot;  // L"::mtp"

// ---- paths ------------------------------------------------------------------------

// Whether `path` is a device's (a device, one of its storages, or under one).
bool is_mtp(const fx::PathStr& path);

struct Where
{
    fx::PathStr               device;          // its key
    uint32_t                  storage = 0;     // 0: the device itself (its storages)
    std::vector<fx::PathStr>  parts;           // the folders under the storage, and the item
};
bool         split(const fx::PathStr& path, Where& out);
fx::PathStr path_of(const fx::PathStr& device, uint32_t storage = 0, const std::vector<fx::PathStr>& parts = {});

// The path a window opens for a device: its only storage, or the device (its storages).
fx::PathStr open_path(const fx::PathStr& device);
// The path as shown: "Pixel 8\DCIM", "Pixel 8\SD card\DCIM".
fx::PathStr display(const fx::PathStr& path);
// Its crumbs as shown, each with the path it goes to.
std::vector<std::pair<fx::PathStr, fx::PathStr>> crumbs(const fx::PathStr& path);
// The folder above: a storage's root goes to the device when it has several,
// else (and from the device) "" -- the caller's own place above all devices.
fx::PathStr up(const fx::PathStr& path);
// A typed path ("Pixel 8\DCIM") as a device path; "" when its first part
// is no device connected now.
fx::PathStr parse_display(const fx::PathStr& typed);
// A path the shell gives for a phone ("::{20D04FE0-...}\\\?\usb#...#{6ac27878-...}\SID-{10001,...}")
// as the device's own: the device, or its storage. "" when it is not one.
fx::PathStr from_shell(const fx::PathStr& shell_path);
// Whether a shell path is a phone's at all (from_shell() may not know it yet: still opening).
bool         is_shell_device(const fx::PathStr& shell_path);
// The last part as shown (the item's name; the storage's or the device's).
fx::PathStr leaf(const fx::PathStr& path);

// ---- devices ----------------------------------------------------------------------

enum class Kind { Phone, Camera, Player, Other };

struct Storage
{
    uint32_t     id = 0;
    fx::PathStr  description;     // "Internal shared storage"
    uint64_t     capacity = 0, free = 0;
    bool         read_only = false;
};

struct Device
{
    fx::PathStr          key;           // what its paths use
    fx::PathStr          name;          // "Pixel 8" (two of one name are told apart)
    fx::PathStr          manufacturer, model;
    Kind                 kind = Kind::Other;
    bool                 ready = false;   // opened, and its storages known
    // Why it shows nothing: "Unlock the phone and pick File transfer", an error. "" when fine.
    fx::PathStr          note;
    std::vector<Storage> storages;
    bool                 partial_read = false, partial_write = false;   // what it can do in chunks
    // Another program holds it (`note` says who) and can be asked to let go:
    // take() does. Only where a device is one program's at a time (not Windows).
    bool                 asks = false;
};

// Starts finding devices (and again whenever rescan() says so). `changed` is
// called (on an engine thread) when a device came, went, or its storages or
// state changed; `folder` when what a folder holds changed (an event of the
// device, or Filo's own operation): the folder's path.
void start(std::function<void()> changed, std::function<void(const fx::PathStr& folder)> folder);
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
void keep_asides(const fx::PathStr& file, std::function<bool(unsigned long pid)> alive,
                 std::function<void(const fx::PathStr& folder, const fx::PathStr& text)> said);

// The devices now (a copy), in the order they came.
std::vector<Device> devices();
bool                device(const fx::PathStr& key, Device& out);
// Whether the device is connected at all (still opening counts).
bool                present(const fx::PathStr& key);
// A device that `asks`: the program holding it is asked to let go (the
// desktop's phone folder is ejected), and the device opened. The caller has
// the user's yes.
void                take(const fx::PathStr& key);
// The device a path is on, and the storage (0 for the device itself).
bool                device_of(const fx::PathStr& path, Device& out);

// ---- reading -----------------------------------------------------------------------

// What `path` holds, into `out` (emptied first). An item's path is the
// folder's joined with its name; only the devices' and a device's storages'
// listings have out.paths (a storage is named otherwise than its path).
// Kept from the last time unless `fresh`; a device or storage path lists its
// storages / the device's. Blocks: never on the frame thread. False when it
// could not (out.error: ERROR_PATH_NOT_FOUND, ERROR_NOT_READY (locked),
// ERROR_DEVICE_NOT_CONNECTED, ERROR_CANCELLED...).
bool list(const fx::PathStr& path, Listing& out, const std::atomic<bool>& cancel, bool fresh = false);
// The same only from what is kept: false when the folder was never listed.
bool cached(const fx::PathStr& path, Listing& out);

// One item: whether it is there, a folder, its size and date.
struct Info
{
    bool         dir = false;
    uint64_t     size = 0;
    int64_t      mtime = 0;           // FILETIME ticks, UTC; 0 not known
    fx::PathStr  name;
};
bool stat(const fx::PathStr& path, Info& out, const std::atomic<bool>* cancel = nullptr);

// Everything under `path` (a folder), walked once and kept: `found` is called
// with each folder's entries as they come (rel = the folder under `path`, ""
// for itself). Later walks of the same storage take what is kept (no device
// round trip). False when cancelled or failed.
bool walk(const fx::PathStr& path, const std::atomic<bool>& cancel,
          const std::function<void(const fx::PathStr& rel, const Listing& entries)>& found);
// Whether everything under `path` is kept (a walk reached its end, and no
// change since needs a new one).
bool walked(const fx::PathStr& path);
// A folder's size from what is kept: false when not all under it is kept.
bool kept_size(const fx::PathStr& path, uint64_t& bytes);

// The device's own thumbnail of a picture or a video (a JPEG, usually), at
// the lowest priority and not while a transfer runs on the device. Empty when
// there is none.
std::vector<uint8_t> thumbnail(const fx::PathStr& path, const std::atomic<bool>* cancel = nullptr);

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
    std::function<void(const fx::PathStr& folder)> unread;
};

// Each blocks (a job's thread). `error` says what went wrong; `made` the new item's path.
bool make_folder(const fx::PathStr& dir, const fx::PathStr& name, fx::PathStr& made, fx::PathStr& error);
bool make_file(const fx::PathStr& dir, const fx::PathStr& name, fx::PathStr& made, fx::PathStr& error);
bool rename(const fx::PathStr& path, const fx::PathStr& name, fx::PathStr& made, fx::PathStr& error);
// For good (a folder with all in it).
bool remove(const fx::PathStr& path, fx::PathStr& error);

// A device file onto the PC (`dest` its whole path; replaced when there). A
// file cancelled or failed half-way is deleted. Its date is kept.
bool download(const fx::PathStr& src, const fx::PathStr& dest, Control& c, fx::PathStr& error);
// A PC file into a device folder, as `name` (an item of that name there is
// replaced). Half-way: deleted.
bool upload(const fx::PathStr& src, const fx::PathStr& dir, const fx::PathStr& name, Control& c, fx::PathStr& made,
            fx::PathStr& error);
// From one device item to a device folder: on the same device by the device
// itself (CopyObject / MoveObject) when it can, else through the PC in chunks.
bool copy_on(const fx::PathStr& src, const fx::PathStr& dir, const fx::PathStr& name, Control& c, fx::PathStr& made,
             fx::PathStr& error);
bool move_on(const fx::PathStr& src, const fx::PathStr& dir, const fx::PathStr& name, Control& c, fx::PathStr& made,
             fx::PathStr& error);
// Whether a move between those two is the device's own (no bytes moved).
bool same_storage(const fx::PathStr& a, const fx::PathStr& b);
// Whether move_on() from `src` into folder `dir` is the device's own move
// (one MoveObject, whatever the item holds): the same device, and it can.
// False: a folder is moved item by item (its caller walks it).
bool moves_itself(const fx::PathStr& src, const fx::PathStr& dir);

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
std::unique_ptr<Reader> open_reader(const fx::PathStr& path, fx::PathStr& error);

// ---- diagnostics ---------------------------------------------------------------------

// What a device says it can do: its operations, extension.
fx::PathStr describe(const fx::PathStr& key);

} // namespace mtp
} // namespace fx
