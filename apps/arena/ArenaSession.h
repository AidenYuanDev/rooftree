/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * One logged in connection. Created by ArenaSocket once the
 * WebSocket handshake presented a valid ticket (or by ArenaKcpConnection once a KCP Hello did),
 * then owned by World and updated on the world thread. It sends through an ArenaConnection, it
 * doesn't know which transport that is.
 *
 * Messages are FlatBuffers packets (ArenaPackets.h). The network thread reads and verifies them and
 * queues them here (QueueMessage); Update() runs them on the world thread through a handler table:
 * each opcode names the handler and the session status it is valid in.
 *
 * Handlers and what waits (the player's row) are coroutines the session spawns: one runs right away
 * up to its first co_await that waits, so one that doesn't wait is done before the next message. A
 * database query is awaited with WhenReady and goes on in a later Update(). The session destroys
 * those still waiting when it goes, so they may use it freely; after a co_await check again what
 * may have changed meanwhile (the player kicked, a unit gone). What one lets out is logged and the
 * player kicked: a handler stopped halfway may have left the player as no rule allows.
 */

#ifndef ARENA_SESSION_H
#define ARENA_SESSION_H

#include "ArenaPackets.h"
#include "CoroutineScope.h"
#include "DatabaseEnvFwd.h"
#include "Define.h"
#include "FuturePoller.h"
#include "MPSCQueue.h"
#include "Task.h"
#include "WebSocketFrame.h"

#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>

class ArenaConnection;
class Player;

enum SessionStatus {
  STATUS_LOADING,  // waiting for the player's row
  STATUS_IN_GAME
};

class ArenaSession {
 public:
  // unitClass: a fresh player's (UnitClass); one taken over keeps its own
  ArenaSession(
      uint32 accountId,
      std::string name,
      uint8 unitClass,
      std::shared_ptr<ArenaConnection> connection);
  ~ArenaSession();

  ArenaSession(ArenaSession const&) = delete;
  ArenaSession& operator=(ArenaSession const&) = delete;

  uint32 GetAccountId() const { return _accountId; }
  std::string const& GetName() const { return _name; }
  SessionStatus GetStatus() const { return _status; }
  Player* GetPlayer() const { return _player.get(); }

  // Network thread. False if the client floods us, the caller closes the connection
  bool QueueMessage(std::unique_ptr<ClientMessage> message);

  // World thread from here on

  // Runs queued messages and the coroutines whose query is back. False once the session is to be
  // removed
  bool Update(uint32 diff);

  // Runs task now, up to its first co_await that waits; destroyed with the session if still waiting
  void Spawn(Rooftree::Task<void> task) { _coroutines.Spawn(std::move(task)); }

  // co_await: what another thread finishes (a database query), the coroutine goes on in a later
  // Update()
  template <typename T>
  [[nodiscard]] auto WhenReady(std::future<T> future) {
    return _futures.WhenReady(std::move(future));
  }

  void LoadPlayer();
  // Relog: the player of the account's previous session
  void TakeOverPlayer(std::unique_ptr<Player> player);
  std::unique_ptr<Player> ReleasePlayer();

  // A broadcast builds its packet once for everyone. unreliable: may be lost (KCP)
  void Send(ServerPacket const& packet, bool unreliable = false);

  // Closes the connection with a reason the client shows; Update() returns false afterwards
  void KickPlayer(
      std::string_view reason,
      Rooftree::Net::WebSocket::CloseCode code =
          Rooftree::Net::WebSocket::CloseCode::PolicyViolation);
  bool IsKicked() const { return _kicked; }
  bool IsSocketOpen() const;

  Rooftree::Task<void> HandlePing(ClientPacket<Arena::Ping> ping);
  Rooftree::Task<void> HandleInput(ClientPacket<Arena::Input> input);
  Rooftree::Task<void> HandleChat(ClientPacket<Arena::Chat> chat);
  Rooftree::Task<void> HandleSetTarget(ClientPacket<Arena::SetTarget> setTarget);
  Rooftree::Task<void> HandleCastSpell(ClientPacket<Arena::CastSpell> castSpell);
  Rooftree::Task<void> HandleCancelCast(ClientPacket<Arena::CancelCast> cancelCast);
  Rooftree::Task<void> HandleAttack(ClientPacket<Arena::Attack> attack);

  // What the client was last told of each unit it sees,
  // by id, besides where it is (World::SendFrames)
  struct SentUnitInfo {
    uint32 MaxHealth = 0;
    uint32 MaxMana = 0;
    uint8 Power = 0;
    uint8 Class = 0;
    uint32 Target = 0;
    uint32 AttackTarget = 0;
    uint8 ComboPoints = 0;
    float Speed = 0.0f;
    uint32 Score = 0;
    uint32 Total = 0;
    uint32 Kills = 0;
    uint32 Deaths = 0;
    bool Boss = false;

    bool operator==(SentUnitInfo const&) const = default;
  };
  std::unordered_map<uint32, SentUnitInfo>& GetSentUnits() { return _sentUnits; }

 private:
  Rooftree::Task<void> LoadPlayerRow();
  // takenOver: from another connection or one that went, where it stands
  void OnPlayerLoaded(std::unique_ptr<Player> player, bool takenOver);
  void SendSpells();

  uint32 _accountId;
  std::string _name;
  uint8 _class;
  std::shared_ptr<ArenaConnection> _connection;
  std::unique_ptr<Player> _player;
  SessionStatus _status = STATUS_LOADING;
  bool _kicked = false;

  MPSCQueue<ClientMessage> _recvQueue;
  std::atomic<uint32> _queuedMessages = 0;
  Rooftree::FuturePoller _futures;

  uint32 _idleTime = 0;
  uint32 _chatCooldown = 0;  // ms until the next chat line is accepted
  std::unordered_map<uint32, SentUnitInfo> _sentUnits;

  // Last: destroyed first, while what its coroutines use is still there
  Rooftree::CoroutineScope _coroutines;
};

#endif  // ARENA_SESSION_H
