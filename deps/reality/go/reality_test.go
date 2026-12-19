/*
 * This file is part of Rooftree, under the GNU GPL, version 3 or later: see COPYING.
 *
 * How a connection ends once the C++ side closed its end, with TCP itself in place of REALITY: what
 * tests/reality can't see from outside, or would wait too long for.
 */
package main

import (
	"context"
	"errors"
	"io"
	"net"
	"os"
	"syscall"
	"testing"
	"time"
)

func init() {
	lingerTimeout = 500 * time.Millisecond
	hangUpCheck = 50 * time.Millisecond
}

// The peer's TCP connection, the C++ side's end, and a channel closed when run lets go
func start(t *testing.T) (*net.TCPConn, *net.UnixConn, chan struct{}) {
	t.Helper()
	must := func(err error) {
		t.Helper()
		if err != nil {
			t.Fatal(err)
		}
	}
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	must(err)
	defer listener.Close()
	peer, err := net.Dial("tcp", listener.Addr().String())
	must(err)
	server, err := listener.Accept()
	must(err)
	pair, err := syscall.Socketpair(syscall.AF_UNIX, syscall.SOCK_STREAM|syscall.SOCK_CLOEXEC, 0)
	must(err)
	ours, err := fdConn(pair[0])
	must(err)
	plain, err := fdConn(pair[1])
	must(err)
	t.Cleanup(func() {
		peer.Close()
		plain.Close()
	})

	done := make(chan struct{})
	go func() {
		defer close(done)
		run(func(_ context.Context, conn net.Conn) (tlsConn, error) {
			return conn.(*net.TCPConn), nil
		}, server, ours.(*net.UnixConn))
	}()
	_, err = io.ReadFull(plain, make([]byte, 1)) // RealityReady
	must(err)
	return peer.(*net.TCPConn), plain.(*net.UnixConn), done
}

// Writes until nothing moves anymore. How much that was
func fill(t *testing.T, plain *net.UnixConn) (total int) {
	t.Helper()
	for {
		plain.SetWriteDeadline(time.Now().Add(300 * time.Millisecond))
		n, err := plain.Write(make([]byte, 64<<10))
		total += n
		if errors.Is(err, os.ErrDeadlineExceeded) {
			return total
		}
		if err != nil {
			t.Fatal(err)
		}
	}
}

func expectDone(t *testing.T, done chan struct{}) {
	t.Helper()
	select {
	case <-done:
	case <-time.After(10 * time.Second):
		t.Fatal("the connection is still held")
	}
}

func TestClosedWhileThePeerDoesNotRead(t *testing.T) {
	_, plain, done := start(t)
	fill(t, plain)
	plain.Close()
	expectDone(t, done)
}

func TestClosedWhileThePeerIsIdle(t *testing.T) {
	_, plain, done := start(t)
	plain.Close()
	expectDone(t, done)
}

// Slow isn't gone: without a close nothing ends a write
func TestOpenWhileThePeerDoesNotRead(t *testing.T) {
	peer, plain, done := start(t)
	total := fill(t, plain)
	select {
	case <-done:
		t.Fatal("the connection ended though the plain end is open")
	case <-time.After(3 * lingerTimeout):
	}
	plain.CloseWrite()
	if n, err := io.Copy(io.Discard, peer); err != nil || n != int64(total) {
		t.Fatalf("%d of %d bytes, %v", n, total, err)
	}
	peer.Close()
	expectDone(t, done)
}

// What was written before the close still arrives when the peer starts reading in time
func TestClosedThenThePeerReads(t *testing.T) {
	peer, plain, done := start(t)
	total := fill(t, plain)
	plain.Close()
	time.Sleep(lingerTimeout / 2)
	if n, err := io.Copy(io.Discard, peer); err != nil || n != int64(total) {
		t.Fatalf("%d of %d bytes, %v", n, total, err)
	}
	peer.Close()
	expectDone(t, done)
}
