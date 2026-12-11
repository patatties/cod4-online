#pragma once
// Finds CoD4 servers over UDP, like the game's own browser: the master servers (internet),
// a broadcast on the local network (LAN), or a given list of addresses (favorites, recent).
// Every job runs on its own thread and posts its results to a window:
//   serverMsg: LPARAM = serverproto::Server* (the receiver deletes it), WPARAM = job id
//   statusMsg: LPARAM = std::string* (the receiver deletes it), WPARAM = job id; sent when a job ends
#include <windows.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace browser {

enum class Kind { Internet, Lan, Query };

class Engine {
public:
    Engine(HWND target, UINT serverMsg, UINT statusMsg);
    ~Engine();
    // Each call cancels the running job of the same kind and returns the new job id.
    unsigned Internet(const std::vector<std::string>& masters);  // "host:port" (cod4x in the name tags CoD4x)
    unsigned Lan();
    unsigned Query(const std::vector<std::string>& addresses);  // "host:port"; rows keep that text as key
    bool Busy(Kind kind) const;

private:
    unsigned Start(Kind kind, const std::vector<std::string>& list);
    HWND target_;
    UINT serverMsg_, statusMsg_;
    std::shared_ptr<std::atomic<bool>> cancel_[3];
    std::shared_ptr<std::atomic<bool>> running_[3];
    unsigned nextId_ = 1;
};

}  // namespace browser
