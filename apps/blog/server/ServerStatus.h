/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * What the status page (/zh/status, "看云") shows: how the server is doing, at two scales. A sample a
 * minute (Blog.Status.SampleInterval) for the last 24 hours, 1440 of them; and a point every live
 * window (TakeLive, every Blog.Status.PushInterval: two seconds) for the last five minutes, the
 * page's moving charts. In memory only, a restart starts over.
 *
 * Either: readers (people, as the footer counts them; a sample keeps the most within its minute), open
 * pages, requests (a minute, at the rate of the minute or the window: every one the process was sent,
 * static files included), how long the World's updates took (average, longest), the process's memory
 * and CPU, the host's CPU, load, memory and free disk, and its network and disk traffic in bytes a
 * second. The numbers come from /proc and the file system, read on the main thread (a few small
 * files); elsewhere than Linux they stay 0.
 *
 * Now is the last live window's point, as a panel like x-ui shows it, not the minute's average, which
 * hardly moves late in the minute. Before the first window, or when it is old, now is the minute's.
 *
 * For the admin only (/api/status, and the pushes of StatusFeed.h), and even so nothing that says
 * where or what the server is: no addresses, paths, versions or settings.
 *
 * Main thread only, like everything in BlogWorld.
 */

#pragma once

#include "Admin_generated.h"
#include "Define.h"
#include "Duration.h"

#include <boost/json/object.hpp>

#include <deque>
#include <string>

namespace Blog {
class Presence;

struct StatusSample {
  int64 At = 0;  // a sample's: unix seconds, the end of its minute; a live point's: milliseconds
  uint32 Readers = 0;
  uint32 Pages = 0;
  uint32 Requests = 0;  // per minute
  uint32 UpdateAvgUs = 0;
  uint32 UpdateMaxUs = 0;
  uint32 MemoryMiB = 0;          // the process, resident
  double CpuPercent = 0;         // the process, of all the host's cores
  double HostCpuPercent = 0;     // the host's, all its processes
  double Load = 0;               // the host's, over a minute
  uint32 HostMemoryPercent = 0;  // in use
  uint32 DiskFreePercent = 0;    // of the data's file system
  uint64 NetReceivedBps = 0;     // the host's, bytes a second: interfaces no other one carries too
  uint64 NetSentBps = 0;
  uint64 DiskReadBps = 0;  // the host's whole disks, bytes a second
  uint64 DiskWrittenBps = 0;
};

// Calls f(name, member) for every measure of a StatusSample but At, name as in the JSON and Admin.fbs
template <class F>
void ForEachStatusMeasure(F&& f) {
  f("readers", &StatusSample::Readers);
  f("pages", &StatusSample::Pages);
  f("requests", &StatusSample::Requests);
  f("updateAvgUs", &StatusSample::UpdateAvgUs);
  f("updateMaxUs", &StatusSample::UpdateMaxUs);
  f("memoryMiB", &StatusSample::MemoryMiB);
  f("cpuPercent", &StatusSample::CpuPercent);
  f("hostCpuPercent", &StatusSample::HostCpuPercent);
  f("load", &StatusSample::Load);
  f("hostMemoryPercent", &StatusSample::HostMemoryPercent);
  f("diskFreePercent", &StatusSample::DiskFreePercent);
  f("netReceivedBps", &StatusSample::NetReceivedBps);
  f("netSentBps", &StatusSample::NetSentBps);
  f("diskReadBps", &StatusSample::DiskReadBps);
  f("diskWrittenBps", &StatusSample::DiskWrittenBps);
}

class ServerStatus {
 public:
  // How long the live points are kept
  static constexpr Seconds RecentSpan = 5min;

  ServerStatus();

  // Where the uploads are: the disk whose free space is shown
  void SetDataDirectory(std::string directory) { _dataDirectory = std::move(directory); }
  // Blog.Status.SampleInterval
  void SetSampleInterval(Milliseconds interval) { _sampleInterval = interval; }
  void SetChatStats(uint64 messagesTotal, uint32 channelsCount) {
    _chatMessagesTotal = messagesTotal;
    _chatChannelsCount = channelsCount;
  }
  uint64 GetChatMessagesTotal() const { return _chatMessagesTotal; }
  uint32 GetChatChannelsCount() const { return _chatChannelsCount; }

  // Every update, with how long its work took
  void Update(uint32 diff, std::chrono::microseconds updateTime, Presence const& presence);
  // Ends the live window, keeping its point, and starts the next: every Blog.Status.PushInterval
  void TakeLive(Presence const& presence);

  // Now, the samples after since (unix seconds, 0: all) and the live points after recentSince (unix
  // milliseconds, 0: all)
  boost::json::object ToJson(int64 since, int64 recentSince, Presence const& presence) const;
  // The same as an admin's Status table (Admin.fbs)
  flatbuffers::Offset<Blog::Admin::Status> BuildTable(
      flatbuffers::FlatBufferBuilder& builder,
      int64 since,
      int64 recentSince,
      Presence const& presence) const;

  Seconds GetUptime() const;
  std::deque<StatusSample> const& GetSamples() const { return _samples; }
  std::deque<StatusSample> const& GetRecent() const { return _recent; }
  // Now: what the minute so far makes of it
  StatusSample Probe(Presence const& presence) const;
  // Now as the page shows it: the last live point (At in seconds), if it is recent; Probe if not
  StatusSample ProbeLive(Presence const& presence) const;

  // What the rates are worked out from: the counters of /proc, each only growing
  struct Counters {
    uint64 Requests = 0;
    uint64 CpuTicks = 0;  // the process's
    uint64 HostBusy = 0;  // the host's, clock ticks of all its cores
    uint64 HostTotal = 0;
    uint64 NetReceived = 0;
    uint64 NetSent = 0;
    uint64 DiskRead = 0;
    uint64 DiskWritten = 0;
  };

 private:
  void TakeSample(Presence const& presence);
  // The numbers that are as they are now, not over a while: readers, memory, load, disk
  StatusSample ReadGauges(Presence const& presence) const;

  std::string _dataDirectory;
  Milliseconds _sampleInterval = 1min;
  TimePoint _start;
  std::deque<StatusSample> _samples;
  std::deque<StatusSample> _recent;  // At in milliseconds

  // The minute being counted
  TimePoint _minuteStart;
  Milliseconds _sinceSample = 0ms;
  Counters _minuteBefore;
  uint32 _updates = 0;
  std::chrono::microseconds _updateTotal{};
  std::chrono::microseconds _updateMax{};
  uint32 _readersPeak = 0;
  uint64 _chatMessagesTotal = 0;
  uint32 _chatChannelsCount = 0;

  // The live window being counted
  TimePoint _liveStart;
  TimePoint _liveTaken;  // when the last point was: TimePoint() for none yet
  Counters _liveBefore;
  uint32 _liveUpdates = 0;
  std::chrono::microseconds _liveUpdateTotal{};
  std::chrono::microseconds _liveUpdateMax{};
};
}  // namespace Blog
