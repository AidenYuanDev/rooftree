/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 */

#include "ServerStatus.h"

#include "Presence.h"
#include "WorldHttpService.h"

#include <boost/json/array.hpp>
#include <boost/json/value_from.hpp>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Blog {
namespace {
constexpr std::size_t SampleCount = 24 * 60;

// The process's CPU time so far, in clock ticks:
// utime and stime of /proc/self/stat. 0 without /proc
uint64 ReadCpuTicks() {
  std::ifstream file("/proc/self/stat");
  std::string stat((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  // The name in parentheses may have spaces, the fields after it don't
  std::size_t end = stat.rfind(')');
  if (end == std::string::npos)
    return 0;

  std::istringstream fields(stat.substr(end + 1));
  std::string field;
  uint64 utime = 0;
  uint64 stime = 0;
  // State is the first, utime the 12th, stime the 13th
  for (int i = 0; i < 11 && fields >> field; ++i) {
  }
  fields >> utime >> stime;
  return utime + stime;
}

uint32 ReadResidentMiB() {
  std::ifstream statm("/proc/self/statm");
  uint64 pages = 0;
  uint64 resident = 0;
  if (!(statm >> pages >> resident))
    return 0;
  return uint32(resident * uint64(sysconf(_SC_PAGESIZE)) / (1024 * 1024));
}

double ReadLoad() {
  std::ifstream loadavg("/proc/loadavg");
  double load = 0;
  loadavg >> load;
  return load;
}

uint32 ReadHostMemoryPercent() {
  std::ifstream meminfo("/proc/meminfo");
  uint64 total = 0;
  uint64 available = 0;
  std::string key;
  uint64 value = 0;
  std::string unit;
  while (meminfo >> key >> value >> unit) {
    if (key == "MemTotal:") {
      total = value;
    } else if (key == "MemAvailable:") {
      available = value;
    }
  }
  return total && available <= total ? uint32((total - available) * 100 / total) : 0;
}

uint32 ReadDiskFreePercent(std::string const& directory) {
  // Before the first upload the directory may not be there yet: the disk it will be on
  std::error_code error;
  std::filesystem::path path =
      std::filesystem::absolute(directory.empty() ? "." : directory, error);
  while (!error && !std::filesystem::exists(path, error) && path.has_relative_path())
    path = path.parent_path();
  std::filesystem::space_info space = std::filesystem::space(path, error);
  if (error || !space.capacity || space.capacity == std::uintmax_t(-1))
    return 0;
  return uint32(space.available * 100 / space.capacity);
}

double Round1(double value) {
  return std::round(value * 10) / 10;
}

// Whether no other interface carries name's traffic too: not the loopback, nor bridges (docker0,
// br0: their ports' traffic) and container veths, nor tunnels (tun, WireGuard, Tailscale: type
// "none", whose traffic goes out again on a real interface, wrapped)
bool IsCountedInterface(std::string const& name) {
  if (name.starts_with("veth"))
    return false;
  std::error_code error;
  std::filesystem::path sys = std::filesystem::path("/sys/class/net") / name;
  if (std::filesystem::exists(sys / "bridge", error))
    return false;
  std::ifstream typeFile(sys / "type");
  int type = 0;
  // ARPHRD_LOOPBACK, ARPHRD_NONE
  return !(typeFile >> type) || (type != 772 && type != 65534);
}

// The host's network traffic so far, received and sent bytes, of /proc/net/dev: of the
// interfaces IsCountedInterface counts
std::pair<uint64, uint64> ReadNetBytes() {
  std::ifstream dev("/proc/net/dev");
  std::string line;
  uint64 received = 0;
  uint64 sent = 0;
  // Two lines of headings, then "  eth0: rx_bytes rx_packets ... (8 numbers) tx_bytes ..."
  for (int i = 0; i < 2 && std::getline(dev, line); ++i) {
  }
  while (std::getline(dev, line)) {
    std::size_t colon = line.find(':');
    if (colon == std::string::npos)
      continue;
    std::string name = line.substr(0, colon);
    name.erase(0, name.find_first_not_of(' '));
    if (name == "lo" || !IsCountedInterface(name))
      continue;
    std::istringstream fields(line.substr(colon + 1));
    uint64 values[9] = {};
    for (uint64& value : values)
      fields >> value;
    received += values[0];
    sent += values[8];
  }
  return {received, sent};
}

// The host's disks' reads and writes so far, bytes, of /proc/diskstats: whole disks only (the ones
// in /sys/block), not their partitions, nor loop, RAM, device-mapper or RAID devices over them
std::pair<uint64, uint64> ReadDiskBytes() {
  std::ifstream stats("/proc/diskstats");
  std::string line;
  uint64 read = 0;
  uint64 written = 0;
  // major minor name reads merged sectors_read ms writes merged sectors_written ...
  while (std::getline(stats, line)) {
    std::istringstream fields(line);
    uint64 major = 0;
    uint64 minor = 0;
    std::string name;
    uint64 values[7] = {};
    if (!(fields >> major >> minor >> name))
      continue;
    for (uint64& value : values)
      fields >> value;
    if (name.starts_with("loop") || name.starts_with("ram") || name.starts_with("zram") ||
        name.starts_with("dm-") || name.starts_with("md") || name.starts_with("sr"))
      continue;
    std::error_code error;
    if (!std::filesystem::exists("/sys/block/" + name, error))
      continue;
    // Sectors of 512 bytes, whatever the disk's own
    read += values[2] * 512;
    written += values[6] * 512;
  }
  return {read, written};
}

// Per second over seconds, of a counter that only grows (a wrap or a reset: 0)
uint64 Rate(uint64 now, uint64 before, double seconds) {
  return now >= before && seconds > 0 ? uint64(double(now - before) / seconds + 0.5) : 0;
}

// The host's CPU time so far, busy and in all, clock ticks of all its cores: the first line of
// /proc/stat (user nice system idle iowait irq softirq steal; guest is in user already)
std::pair<uint64, uint64> ReadHostCpuTicks() {
  std::ifstream stat("/proc/stat");
  std::string cpu;
  uint64 values[8] = {};
  if (!(stat >> cpu) || cpu != "cpu")
    return {0, 0};
  for (uint64& value : values)
    stat >> value;
  uint64 total = 0;
  for (uint64 value : values)
    total += value;
  uint64 idle = values[3] + values[4];
  return {total - idle, total};
}

ServerStatus::Counters ReadCounters() {
  auto [hostBusy, hostTotal] = ReadHostCpuTicks();
  auto [netReceived, netSent] = ReadNetBytes();
  auto [diskRead, diskWritten] = ReadDiskBytes();
  return {
      .Requests = Rooftree::Server::WorldHttpService::GetRequestCount(),
      .CpuTicks = ReadCpuTicks(),
      .HostBusy = hostBusy,
      .HostTotal = hostTotal,
      .NetReceived = netReceived,
      .NetSent = netSent,
      .DiskRead = diskRead,
      .DiskWritten = diskWritten};
}

// The rates of sample's over seconds, from the counters then and now
void SetRates(
    StatusSample& sample,
    ServerStatus::Counters const& now,
    ServerStatus::Counters const& before,
    double seconds) {
  if (seconds <= 0)
    return;
  double cores = double(std::max<long>(1, sysconf(_SC_NPROCESSORS_ONLN)));
  sample.Requests = uint32(Rate(now.Requests, before.Requests, seconds / 60));
  sample.CpuPercent = now.CpuTicks >= before.CpuTicks
                          ? Round1(
                                double(now.CpuTicks - before.CpuTicks) /
                                double(sysconf(_SC_CLK_TCK)) / seconds / cores * 100)
                          : 0;
  sample.HostCpuPercent = now.HostTotal > before.HostTotal && now.HostBusy >= before.HostBusy
                              ? Round1(
                                    double(now.HostBusy - before.HostBusy) /
                                    double(now.HostTotal - before.HostTotal) * 100)
                              : 0;
  sample.NetReceivedBps = Rate(now.NetReceived, before.NetReceived, seconds);
  sample.NetSentBps = Rate(now.NetSent, before.NetSent, seconds);
  sample.DiskReadBps = Rate(now.DiskRead, before.DiskRead, seconds);
  sample.DiskWrittenBps = Rate(now.DiskWritten, before.DiskWritten, seconds);
}

int64 UnixMilliseconds() {
  return std::chrono::duration_cast<Milliseconds>(SystemTimePoint::clock::now().time_since_epoch())
      .count();
}

// The columns of samples after since: one array per measure, not an object with its keys each
boost::json::object Columns(std::deque<StatusSample> const& samples, int64 since) {
  boost::json::object columns;
  boost::json::array at;
  for (StatusSample const& sample : samples) {
    if (sample.At > since)
      at.push_back(sample.At);
  }
  columns["at"] = std::move(at);
  ForEachStatusMeasure([&](char const* name, auto member) {
    boost::json::array column;
    for (StatusSample const& sample : samples) {
      if (sample.At > since)
        column.push_back(boost::json::value_from(sample.*member));
    }
    columns[name] = std::move(column);
  });
  return columns;
}

flatbuffers::Offset<Admin::StatusSeries> BuildSeries(
    flatbuffers::FlatBufferBuilder& builder,
    std::deque<StatusSample> const& samples,
    int64 since) {
  std::vector<int64> at;
  std::vector<uint32> readers, pages, requests, updateAvg, updateMax, memory, hostMemory, diskFree;
  std::vector<double> cpu, hostCpu, load;
  std::vector<uint64> netReceived, netSent, diskRead, diskWritten;
  for (StatusSample const& sample : samples) {
    if (sample.At <= since)
      continue;
    at.push_back(sample.At);
    readers.push_back(sample.Readers);
    pages.push_back(sample.Pages);
    requests.push_back(sample.Requests);
    updateAvg.push_back(sample.UpdateAvgUs);
    updateMax.push_back(sample.UpdateMaxUs);
    memory.push_back(sample.MemoryMiB);
    cpu.push_back(sample.CpuPercent);
    hostCpu.push_back(sample.HostCpuPercent);
    load.push_back(sample.Load);
    hostMemory.push_back(sample.HostMemoryPercent);
    diskFree.push_back(sample.DiskFreePercent);
    netReceived.push_back(sample.NetReceivedBps);
    netSent.push_back(sample.NetSentBps);
    diskRead.push_back(sample.DiskReadBps);
    diskWritten.push_back(sample.DiskWrittenBps);
  }
  return Admin::CreateStatusSeriesDirect(
      builder,
      &at,
      &readers,
      &pages,
      &requests,
      &updateAvg,
      &updateMax,
      &memory,
      &cpu,
      &load,
      &hostMemory,
      &diskFree,
      &hostCpu,
      &netReceived,
      &netSent,
      &diskRead,
      &diskWritten);
}
}  // namespace

ServerStatus::ServerStatus()
    : _start(TimePoint::clock::now()), _minuteStart(_start), _liveStart(_start) {
  _minuteBefore = ReadCounters();
  _liveBefore = _minuteBefore;
}

Seconds ServerStatus::GetUptime() const {
  return std::chrono::duration_cast<Seconds>(TimePoint::clock::now() - _start);
}

void ServerStatus::Update(
    uint32 diff,
    std::chrono::microseconds updateTime,
    Presence const& presence) {
  ++_updates;
  _updateTotal += updateTime;
  _updateMax = std::max(_updateMax, updateTime);
  ++_liveUpdates;
  _liveUpdateTotal += updateTime;
  _liveUpdateMax = std::max(_liveUpdateMax, updateTime);
  _readersPeak = std::max(_readersPeak, uint32(presence.GetReaderCount()));

  _sinceSample += Milliseconds(diff);
  if (_sinceSample < _sampleInterval)
    return;

  _sinceSample = 0ms;
  TakeSample(presence);
}

StatusSample ServerStatus::ReadGauges(Presence const& presence) const {
  return {
      .At = std::chrono::duration_cast<Seconds>(SystemTimePoint::clock::now().time_since_epoch())
                .count(),
      .Readers = uint32(presence.GetReaderCount()),
      .Pages = uint32(presence.GetViewerCount()),
      .MemoryMiB = ReadResidentMiB(),
      .Load = Round1(ReadLoad()),
      .HostMemoryPercent = ReadHostMemoryPercent(),
      .DiskFreePercent = ReadDiskFreePercent(_dataDirectory),
  };
}

StatusSample ServerStatus::Probe(Presence const& presence) const {
  StatusSample sample = ReadGauges(presence);
  double seconds = std::chrono::duration<double>(TimePoint::clock::now() - _minuteStart).count();

  // Too little of the minute to tell: the last one's
  if (seconds < std::min(5.0, std::chrono::duration<double>(_sampleInterval).count() / 2) &&
      !_samples.empty()) {
    StatusSample const& last = _samples.back();
    StatusSample gauges = sample;
    sample = last;
    sample.At = gauges.At;
    sample.Readers = gauges.Readers;
    sample.Pages = gauges.Pages;
    sample.MemoryMiB = gauges.MemoryMiB;
    sample.Load = gauges.Load;
    sample.HostMemoryPercent = gauges.HostMemoryPercent;
    sample.DiskFreePercent = gauges.DiskFreePercent;
    return sample;
  }

  SetRates(sample, ReadCounters(), _minuteBefore, seconds);
  if (_updates) {
    sample.UpdateAvgUs = uint32(_updateTotal.count() / _updates);
    sample.UpdateMaxUs = uint32(_updateMax.count());
  }
  return sample;
}

void ServerStatus::TakeLive(Presence const& presence) {
  TimePoint now = TimePoint::clock::now();
  Counters counters = ReadCounters();
  StatusSample point = ReadGauges(presence);
  point.At = UnixMilliseconds();
  SetRates(point, counters, _liveBefore, std::chrono::duration<double>(now - _liveStart).count());
  if (_liveUpdates) {
    point.UpdateAvgUs = uint32(_liveUpdateTotal.count() / _liveUpdates);
    point.UpdateMaxUs = uint32(_liveUpdateMax.count());
  }

  _recent.push_back(point);
  int64 oldest = point.At - std::chrono::duration_cast<Milliseconds>(RecentSpan).count();
  while (!_recent.empty() && _recent.front().At <= oldest)
    _recent.pop_front();

  _liveStart = now;
  _liveTaken = now;
  _liveBefore = counters;
  _liveUpdates = 0;
  _liveUpdateTotal = {};
  _liveUpdateMax = {};
}

StatusSample ServerStatus::ProbeLive(Presence const& presence) const {
  // A few windows at most; the pushes stopped long ago otherwise
  if (_recent.empty() || TimePoint::clock::now() - _liveTaken >= 10s)
    return Probe(presence);
  StatusSample sample = _recent.back();
  sample.At /= 1000;
  return sample;
}

void ServerStatus::TakeSample(Presence const& presence) {
  StatusSample sample = Probe(presence);
  sample.Readers = std::max(sample.Readers, _readersPeak);
  _samples.push_back(sample);
  if (_samples.size() > SampleCount)
    _samples.pop_front();

  _minuteStart = TimePoint::clock::now();
  _minuteBefore = ReadCounters();
  _updates = 0;
  _updateTotal = {};
  _updateMax = {};
  _readersPeak = 0;
}

boost::json::object ServerStatus::ToJson(
    int64 since,
    int64 recentSince,
    Presence const& presence) const {
  StatusSample now = ProbeLive(presence);
  boost::json::object current = {
      {"at", now.At},
      {"uptime", GetUptime().count()},
      {"cores", std::max<long>(1, sysconf(_SC_NPROCESSORS_ONLN))},
      {"chatMessagesTotal", _chatMessagesTotal},
      {"chatChannelsCount", _chatChannelsCount},
  };
  ForEachStatusMeasure([&](char const* name, auto member) {
    current[name] = boost::json::value_from(now.*member);
  });

  return {
      {"now", std::move(current)},
      {"interval", std::chrono::duration_cast<Seconds>(_sampleInterval).count()},
      {"series", Columns(_samples, since)},
      {"recent", Columns(_recent, recentSince)},
  };
}

flatbuffers::Offset<Blog::Admin::Status> ServerStatus::BuildTable(
    flatbuffers::FlatBufferBuilder& builder,
    int64 since,
    int64 recentSince,
    Presence const& presence) const {
  StatusSample now = ProbeLive(presence);
  auto current = Admin::CreateStatusNow(
      builder,
      now.At,
      GetUptime().count(),
      now.Readers,
      now.Pages,
      now.Requests,
      now.UpdateAvgUs,
      now.UpdateMaxUs,
      now.MemoryMiB,
      now.CpuPercent,
      now.Load,
      now.HostMemoryPercent,
      now.DiskFreePercent,
      uint32(std::max<long>(1, sysconf(_SC_NPROCESSORS_ONLN))),
      _chatMessagesTotal,
      _chatChannelsCount,
      now.NetReceivedBps,
      now.NetSentBps,
      now.DiskReadBps,
      now.DiskWrittenBps,
      now.HostCpuPercent);
  auto series = BuildSeries(builder, _samples, since);
  auto recent = BuildSeries(builder, _recent, recentSince);
  return Admin::CreateStatus(
      builder, current, std::chrono::duration_cast<Seconds>(_sampleInterval).count(), series,
      recent);
}
}  // namespace Blog
