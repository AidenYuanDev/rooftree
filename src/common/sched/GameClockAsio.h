/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * The world's game time for asio-style code: a wait on a GameClock, or for a Pulse's next Fire (the
 * next frame), as an asio asynchronous operation taking any completion token (a callback,
 * use_awaitable, use_future, deferred...).
 *
 *   Rooftree::AsyncWait(clock, 3s, [](boost::system::error_code error) { ... });
 *   co_await Rooftree::AsyncWait(clock, 3s, boost::asio::use_awaitable);
 *   co_await Rooftree::AsyncNextFire(frameStart, boost::asio::use_awaitable);
 *
 * Start it on the thread that updates the clock (the world's). It completes with no error when the
 * clock reaches the time or the pulse fires, through dispatch on the handler's executor: when that is
 * the context running the world (ClockPump's), or none (a plain callback), the handler runs right
 * there, inside the Update, in the order of its time like a coroutine's Wait. Any other executor gets
 * it later, in that executor's own order: only "after" is certain then.
 *
 * A cancellation signal (bind_cancellation_slot, a timeout's parallel_group...) takes it out and
 * completes it with operation_aborted, posted. Cancel or finish every wait before the clock or the
 * pulse goes: a wait left on one that goes never completes.
 *
 * The framework's coroutines (Task) await the clock directly: this is the bridge for code written
 * against asio.
 */

#pragma once

#include "GameClock.h"
#include "Pulse.h"

#include <boost/asio/associated_cancellation_slot.hpp>
#include <boost/asio/associated_executor.hpp>
#include <boost/asio/async_result.hpp>
#include <boost/asio/cancellation_type.hpp>
#include <boost/asio/dispatch.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/execution/outstanding_work.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/prefer.hpp>
#include <boost/asio/system_executor.hpp>
#include <boost/system/error_code.hpp>

#include <type_traits>
#include <utility>

namespace Rooftree {
namespace Detail {
// An operation's handler, with work on its executor until it is handed on
template <typename Handler>
class AsioCompletion {
 public:
  explicit AsioCompletion(Handler handler)
      : _handler(std::move(handler)),
        _work(
            boost::asio::prefer(
                GetExecutor(_handler),
                boost::asio::execution::outstanding_work.tracked)) {}

  // fn on a cancellation signal, if the handler has a slot
  template <typename Fn>
  void OnCancel(Fn fn) {
    auto slot = boost::asio::get_associated_cancellation_slot(_handler);
    if (slot.is_connected()) {
      slot.assign([fn](boost::asio::cancellation_type type) {
        if (type != boost::asio::cancellation_type::none)
          fn();
      });
    }
  }

  // dispatch: inside the update when its executor runs it; post: never from inside whoever
  // cancelled. this may go meanwhile: what is needed is taken first
  void Complete(boost::system::error_code error, bool dispatch) && {
    if (auto slot = boost::asio::get_associated_cancellation_slot(_handler); slot.is_connected())
      slot.clear();
    auto work = std::move(_work);
    auto completion = [handler = std::move(_handler), error]() mutable {
      std::move(handler)(error);
    };
    if (dispatch)
      boost::asio::dispatch(work, std::move(completion));
    else
      boost::asio::post(work, std::move(completion));
  }

 private:
  static auto GetExecutor(Handler const& handler) {
    return boost::asio::get_associated_executor(handler, boost::asio::system_executor());
  }

  Handler _handler;
  // A value: prefer gives an executor it has nothing to do for back as a reference
  std::remove_cvref_t<decltype(boost::asio::prefer(
      GetExecutor(std::declval<Handler const&>()),
      boost::asio::execution::outstanding_work.tracked))>
      _work;
};

// A wait on a clock. Owns itself from Begin until it completes
template <typename Handler>
class ClockWaitOp final : GameClock::Waiter {
 public:
  static void Begin(GameClock& clock, Milliseconds delay, Handler handler) {
    auto* op = new ClockWaitOp(clock, std::move(handler));
    op->Start(delay);
    op->_completion.OnCancel([op] { op->Abort(); });
  }

 private:
  ClockWaitOp(GameClock& clock, Handler handler)
      : GameClock::Waiter(clock), _completion(std::move(handler)) {}

  void Due() override { Finish(boost::system::error_code(), true); }

  void Abort() {
    if (!IsWaiting())
      return;
    Cancel();
    Finish(boost::asio::error::operation_aborted, false);
  }

  // The operation goes before its handler runs: one that starts another wait may reuse the memory
  void Finish(boost::system::error_code error, bool dispatch) {
    AsioCompletion<Handler> completion = std::move(_completion);
    delete this;
    std::move(completion).Complete(error, dispatch);
  }

  AsioCompletion<Handler> _completion;
};

// A wait for a pulse's next Fire, the same
template <typename Handler>
class PulseWaitOp final : Pulse::Waiter {
 public:
  static void Begin(Pulse& pulse, Handler handler) {
    auto* op = new PulseWaitOp(std::move(handler));
    op->Start(pulse);
    op->_completion.OnCancel([op] { op->Abort(); });
  }

 private:
  explicit PulseWaitOp(Handler handler) : _completion(std::move(handler)) {}

  void Fired() override { Finish(boost::system::error_code(), true); }

  void Abort() {
    if (!IsWaiting())
      return;
    Cancel();
    Finish(boost::asio::error::operation_aborted, false);
  }

  void Finish(boost::system::error_code error, bool dispatch) {
    AsioCompletion<Handler> completion = std::move(_completion);
    delete this;
    std::move(completion).Complete(error, dispatch);
  }

  AsioCompletion<Handler> _completion;
};
}  // namespace Detail

// Completes when clock reaches its now + delay (0: the next update), see above
template <typename CompletionToken>
auto AsyncWait(GameClock& clock, Milliseconds delay, CompletionToken&& token) {
  return boost::asio::async_initiate<CompletionToken, void(boost::system::error_code)>(
      [](auto handler, GameClock* clock, Milliseconds delay) {
        Detail::ClockWaitOp<decltype(handler)>::Begin(*clock, delay, std::move(handler));
      },
      token, &clock, delay);
}

// Completes at the pulse's next Fire (the world's next frame), see above
template <typename CompletionToken>
auto AsyncNextFire(Pulse& pulse, CompletionToken&& token) {
  return boost::asio::async_initiate<CompletionToken, void(boost::system::error_code)>(
      [](auto handler, Pulse* pulse) {
        Detail::PulseWaitOp<decltype(handler)>::Begin(*pulse, std::move(handler));
      },
      token, &pulse);
}
}  // namespace Rooftree
