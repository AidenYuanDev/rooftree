/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * REALITY as a layer over a connected TCP socket, as a C library (-buildmode=c-archive): the
 * protocol lives in Go (github.com/xtls/reality, and uTLS for a ClientHello like Chrome's),
 * RealityStream.h is what C++ uses.
 *
 * RealityConnect and RealityAccept take a TCP fd over (the caller must not use or close it again)
 * and return at once with another: one end of a socketpair that carries the plain text. The
 * handshake runs in the background. It is done when one byte, RealityReady, arrives on that fd,
 * before any data; the end of the stream instead means that it failed. Nothing is written to the
 * fd before that byte, closing it ends the handshake.
 *
 * With REALITY_DEBUG=1 in the environment failures go to stderr, with 2 the server's steps as well.
 */
package main

/*
enum { RealityReady = 1 };
*/
import "C"

import (
	"context"
	"crypto/ecdh"
	"encoding/base64"
	"encoding/hex"
	"errors"
	"fmt"
	"net"
	"os"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"

	"github.com/xtls/reality"
	"golang.org/x/sys/unix"
)

// The client's handshake, and the server's connection to its target. How long a client may take
// with its hello is up to the C++ side, which closes its fd
const handshakeTimeout = 15 * time.Second

// Variables only for the tests, which don't wait that long
var (
	// How long the peer may stay silent once our side ended its stream, and how long it may take
	// with what is still to be written (64 KiB at a time) once the plain fd is closed
	lingerTimeout = 30 * time.Second
	// How often a write that doesn't get on looks whether the plain fd is closed
	hangUpCheck = 5 * time.Second
)

type tlsConn interface {
	net.Conn
	CloseWrite() error
}

type handshaker func(ctx context.Context, conn net.Conn) (tlsConn, error)

var (
	contexts  sync.Map // C.int -> handshaker
	nextMutex sync.Mutex
	next      C.int
)

func register(shake handshaker) C.int {
	nextMutex.Lock()
	defer nextMutex.Unlock()
	next++
	contexts.Store(next, shake)
	return next
}

func report(what string, err error) {
	if os.Getenv("REALITY_DEBUG") != "" {
		fmt.Fprintf(os.Stderr, "reality: %s: %v\n", what, err)
	}
}

func parseShortID(text string) (id [8]byte, err error) {
	if len(text) > 16 {
		return id, errors.New("short id longer than 8 bytes")
	}
	if _, err = hex.Decode(id[:], []byte(text)); err != nil {
		return id, fmt.Errorf("short id: %w", err)
	}
	return id, nil
}

// Registers the handshake, or leaves in *why what is wrong, for the caller to free()
func result(shake handshaker, err error, why **C.char) C.int {
	if err != nil {
		*why = C.CString(err.Error())
		return -1
	}
	return register(shake)
}

func parseKey(text string) ([]byte, error) {
	key, err := base64.RawURLEncoding.DecodeString(text)
	if err != nil || len(key) != 32 {
		return nil, errors.New("not an X25519 key: 32 bytes in base64url without padding")
	}
	return key, nil
}

// A client's context, -1 if something isn't valid. The key is the server's public one
//
//export RealityClientNew
func RealityClientNew(serverName, publicKey, shortID *C.char, why **C.char) C.int {
	c, err := newClient(C.GoString(serverName), C.GoString(publicKey), C.GoString(shortID))
	if err != nil {
		return result(nil, err, why)
	}
	return result(c.handshake, nil, why)
}

func newClient(serverName, publicKey, shortID string) (*client, error) {
	if serverName == "" {
		return nil, errors.New("no server name")
	}
	key, err := parseKey(publicKey)
	if err != nil {
		return nil, err
	}
	c := &client{serverName: serverName}
	if c.publicKey, err = ecdh.X25519().NewPublicKey(key); err != nil {
		return nil, err
	}
	c.shortID, err = parseShortID(shortID)
	return c, err
}

// A server's context, -1 if something isn't valid. The short ids are separated by commas (an
// empty one is valid), the target is the host:port strangers are sent to. Learns in the background what the target sends
// after a handshake, to send the same
//
//export RealityServerNew
func RealityServerNew(serverName, privateKey, shortIDs, target *C.char, why **C.char) C.int {
	c, err := newServer(
		C.GoString(serverName), C.GoString(privateKey), C.GoString(shortIDs), C.GoString(target))
	if err != nil {
		return result(nil, err, why)
	}
	go reality.DetectPostHandshakeRecordsLens(c)
	return result(func(ctx context.Context, conn net.Conn) (tlsConn, error) {
		return reality.Server(ctx, conn, c)
	}, nil, why)
}

func newServer(serverName, privateKey, shortIDs, target string) (*reality.Config, error) {
	if serverName == "" {
		return nil, errors.New("no server name")
	}
	if _, _, err := net.SplitHostPort(target); err != nil {
		return nil, fmt.Errorf("target: %w", err)
	}
	key, err := parseKey(privateKey)
	if err != nil {
		return nil, err
	}
	var dialer net.Dialer
	c := &reality.Config{
		DialContext:            dialer.DialContext,
		Type:                   "tcp",
		Dest:                   target,
		ServerNames:            map[string]bool{serverName: true},
		ShortIds:               map[[8]byte]bool{},
		SessionTicketsDisabled: true,
		Show:                   os.Getenv("REALITY_DEBUG") == "2",
	}
	if c.PrivateKey, err = ecdh.X25519().NewPrivateKey(key); err != nil {
		return nil, err
	}
	for text := range strings.SplitSeq(shortIDs, ",") {
		id, err := parseShortID(text)
		if err != nil {
			return nil, err
		}
		c.ShortIds[id] = true
	}
	return c, nil
}

// Connections already made go on
//
//export RealityFree
func RealityFree(handle C.int) { contexts.Delete(handle) }

// The client's side on a connected TCP socket. The plain fd, or -1, tcp closed either way
//
//export RealityConnect
func RealityConnect(handle C.int, tcp C.int) C.int { return wrap(handle, tcp) }

// The server's side on an accepted TCP socket. Whoever isn't a client of ours is connected to the
// target and the plain fd ends without data. The plain fd, or -1, tcp closed either way
//
//export RealityAccept
func RealityAccept(handle C.int, tcp C.int) C.int { return wrap(handle, tcp) }

func wrap(handle C.int, tcp C.int) C.int {
	conn, err := fdConn(int(tcp))
	if err != nil {
		report("tcp fd", err)
		return -1
	}
	shake, ok := contexts.Load(handle)
	if !ok {
		conn.Close()
		return -1
	}
	pair, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		conn.Close()
		return -1
	}
	plain, err := fdConn(pair[0])
	if err != nil {
		conn.Close()
		syscall.Close(pair[1])
		return -1
	}
	go run(shake.(handshaker), conn, plain.(*net.UnixConn))
	return C.int(pair[1])
}

// net.FileConn duplicates the fd: the one given is closed in any case
func fdConn(fd int) (net.Conn, error) {
	file := os.NewFile(uintptr(fd), "")
	if file == nil {
		return nil, os.ErrInvalid
	}
	defer file.Close()
	return net.FileConn(file)
}

// Whether the C++ side closed its end: one only shut down for writing doesn't hang up, unless ours
// is too, and then nobody waits for anything but the rest of what is written either
func hungUp(plain *net.UnixConn) bool {
	raw, err := plain.SyscallConn()
	if err != nil {
		return true
	}
	hup := false
	err = raw.Control(func(fd uintptr) {
		fds := []unix.PollFd{{Fd: int32(fd)}}
		n, _ := unix.Poll(fds, 0)
		hup = n > 0 && fds[0].Revents&unix.POLLHUP != 0
	})
	return hup || err != nil
}

// Writes to the peer for as long as it takes, until the C++ side is gone: a peer that doesn't read
// would hold the connection as long as it stays, with nobody left to close it
type peerWriter struct {
	secure tlsConn
	plain  *net.UnixConn
	gone   atomic.Bool
	check  *time.Timer
}

func newPeerWriter(secure tlsConn, plain *net.UnixConn) *peerWriter {
	w := &peerWriter{secure: secure, plain: plain}
	w.check = time.AfterFunc(time.Hour, func() {
		if hungUp(plain) {
			w.gone.Store(true)
			secure.SetWriteDeadline(time.Now().Add(lingerTimeout))
		} else {
			w.check.Reset(hangUpCheck)
		}
	})
	w.check.Stop()
	return w
}

func (w *peerWriter) write(data []byte) error {
	if w.gone.Load() {
		// A new one for every write: a slow peer still gets everything
		w.secure.SetWriteDeadline(time.Now().Add(lingerTimeout))
	} else {
		w.check.Reset(hangUpCheck)
		defer w.check.Stop()
	}
	_, err := w.secure.Write(data)
	return err
}

// What run does with the connection, which the goroutine reading the plain end looks at
const (
	shaking int32 = iota
	established
	over
)

func run(shake handshaker, conn net.Conn, plain *net.UnixConn) {
	defer func() {
		// A bug here must not take the whole C++ process with it. Only in this goroutine: the ones
		// reality.Server starts for itself have no recover, a panic there does
		if r := recover(); r != nil {
			report("panic", fmt.Errorf("%v", r))
		}
		plain.Close()
		conn.Close()
	}()

	// Reads the plain end from the start, to see it close: that ends a handshake, also the one of a
	// stranger who is talking to the target, which nothing else puts an end to
	var state atomic.Int32
	var secure tlsConn // set before state is established
	sent := make(chan struct{})
	go func() {
		defer close(sent)
		buffer := make([]byte, 64<<10)
		var peer *peerWriter
		for {
			n, err := plain.Read(buffer)
			if state.Load() != established {
				if state.Load() == shaking {
					conn.Close()
				}
				return
			}
			if n > 0 {
				if peer == nil {
					peer = newPeerWriter(secure, plain)
				}
				if e := peer.write(buffer[:n]); e != nil {
					conn.Close()
					return
				}
			}
			if err != nil {
				secure.CloseWrite()
				secure.SetReadDeadline(time.Now().Add(lingerTimeout))
				return
			}
		}
	}()

	ctx, cancel := context.WithTimeout(context.Background(), handshakeTimeout)
	tls, err := shake(ctx, conn)
	cancel()
	if err != nil {
		report("handshake", err)
		state.Store(over)
		plain.Close() // the C++ side needn't wait for the visit
		var site *realSiteError
		if errors.As(err, &site) {
			site.visit()
		}
		return
	}
	secure = tls
	defer secure.Close()
	state.Store(established)
	if _, err = plain.Write([]byte{C.RealityReady}); err != nil {
		return
	}

	buffer := make([]byte, 64<<10)
	for {
		n, err := secure.Read(buffer)
		if n > 0 {
			if _, e := plain.Write(buffer[:n]); e != nil {
				return // the C++ side closed its end
			}
			select {
			case <-sent:
				secure.SetReadDeadline(time.Now().Add(lingerTimeout))
			default:
			}
		}
		if err != nil {
			break
		}
	}
	plain.CloseWrite()
	<-sent
}

func main() {}
