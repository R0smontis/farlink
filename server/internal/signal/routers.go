package signal

import (
	"context"
	"errors"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"

	"github.com/R0smontis/farlink/server/internal/auth"
	"github.com/R0smontis/farlink/server/internal/store"
)

var (
	ErrRouterOffline = errors.New("router is offline")
	ErrWakeFailed    = errors.New("router failed to send Wake-on-LAN packet")
)

type RouterWakeResult struct {
	RequestID   string `json:"request_id"`
	RouterID    string `json:"router_id"`
	MAC         string `json:"mac"`
	Status      string `json:"status"`
	PacketsSent int    `json:"packets_sent"`
}

type routerMessage struct {
	Type        string                 `json:"type"`
	Hosts       []store.RouterLANHost  `json:"hosts"`
	Assignments []store.WakeAssignment `json:"wake_assignments"`
	RequestID   string                 `json:"request_id"`
	Status      string                 `json:"status"`
	PacketsSent int                    `json:"packets_sent"`
}

// Pending acknowledgements belong to one socket, even across reconnects.
type routerClient struct {
	id, tokenHash string
	conn          *websocket.Conn
	writeMu       sync.Mutex
	mu            sync.Mutex
	pending       map[string]chan routerMessage
	reserved      map[string]string // request ID to MAC, for this connection only
	done          chan struct{}
}

func (c *routerClient) send(msg any) error {
	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	return c.writeLocked(msg)
}

func (c *routerClient) writeLocked(msg any) error {
	_ = c.conn.SetWriteDeadline(time.Now().Add(4 * time.Second))
	return c.conn.WriteJSON(msg)
}

func (h *Hub) ServeRouterWS(w http.ResponseWriter, r *http.Request) {
	token, ok := strings.CutPrefix(r.Header.Get("Authorization"), "Bearer ")
	if !ok || !auth.IsLowerHex(token, 32) {
		http.Error(w, "invalid router credential", http.StatusUnauthorized)
		return
	}
	hash := auth.HashToken(token)
	id, err := h.store.AuthenticateRouter(hash)
	if err != nil {
		http.Error(w, "invalid router credential", http.StatusUnauthorized)
		return
	}
	conn, err := h.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	defer conn.Close()
	c := &routerClient{id: id, tokenHash: hash, conn: conn, pending: make(map[string]chan routerMessage), done: make(chan struct{})}
	defer close(c.done)
	// An unbind or credential rotation may have raced the upgrade. Serialize
	// publication with removal, but never hold the hub lock during network I/O.
	h.routerMu.Lock()
	if _, err := h.store.AuthenticateRouter(hash); err != nil {
		h.routerMu.Unlock()
		return
	}
	// Publish as online only once we own the first write. A concurrent wake
	// must never overtake the welcome message, even immediately on reconnect.
	c.writeMu.Lock()
	previous := h.routers[id]
	h.routers[id] = c
	h.routerMu.Unlock()
	if previous != nil {
		_ = previous.conn.Close()
	}
	defer func() {
		h.routerMu.Lock()
		if h.routers[id] == c {
			delete(h.routers, id)
		}
		h.routerMu.Unlock()
	}()

	const idle = 90 * time.Second
	conn.SetReadLimit(1 << 20)
	conn.SetPingHandler(func(data string) error {
		_ = conn.SetReadDeadline(time.Now().Add(idle))
		return conn.WriteControl(websocket.PongMessage, []byte(data), time.Now().Add(4*time.Second))
	})
	err = c.writeLocked(map[string]string{"type": "router_connected", "router_id": id})
	c.writeMu.Unlock()
	if err != nil {
		return
	}
	for {
		_ = conn.SetReadDeadline(time.Now().Add(idle))
		var msg routerMessage
		if err := conn.ReadJSON(&msg); err != nil {
			return
		}
		switch msg.Type {
		case "lan_hosts":
			// A superseded socket with the same credential must not replace
			// the new connection's reservations with an older snapshot.
			h.routerMu.RLock()
			if h.routers[id] != c {
				h.routerMu.RUnlock()
				return
			}
			active, err := h.store.SyncRouterReport(id, hash, msg.Hosts, msg.Assignments, time.Now())
			h.routerMu.RUnlock()
			if errors.Is(err, store.ErrNotFound) {
				return
			}
			status := "ok"
			if err != nil {
				status = "failed"
			}
			current := make(map[string]string)
			if err == nil {
				for _, a := range msg.Assignments {
					current[a.RequestID] = store.RouterMAC(a.MAC)
				}
			}
			c.mu.Lock()
			c.reserved = current
			c.mu.Unlock()
			if err := c.send(map[string]any{"type": "lan_hosts_ack", "status": status, "count": len(msg.Hosts), "active_wake_assignments": active}); err != nil {
				return
			}
		case "wol_result":
			c.mu.Lock()
			if waiter := c.pending[msg.RequestID]; waiter != nil {
				delete(c.pending, msg.RequestID)
				waiter <- msg
			}
			c.mu.Unlock()
		}
	}
}

// DisconnectRevokedRouter preserves a new socket if it already connected with
// the rotated token before the registration handler finished.
func (h *Hub) DisconnectRevokedRouter(id string) {
	h.routerMu.Lock()
	c := h.routers[id]
	if c != nil {
		if _, err := h.store.AuthenticateRouter(c.tokenHash); errors.Is(err, store.ErrNotFound) {
			delete(h.routers, id)
		} else {
			c = nil
		}
	}
	h.routerMu.Unlock()
	if c != nil {
		_ = c.conn.Close()
	}
}

func (h *Hub) IsRouterOnline(id string) bool {
	h.routerMu.RLock()
	defer h.routerMu.RUnlock()
	return h.routers[id] != nil
}

func (c *routerClient) wake(ctx context.Context, mac, assignmentID string) (RouterWakeResult, error) {
	var result RouterWakeResult
	id, err := auth.RandomHex(16)
	if err != nil {
		return result, err
	}
	waiter := make(chan routerMessage, 1)
	msg := map[string]string{"type": "wol_request", "request_id": id, "mac": mac}
	c.mu.Lock()
	if assignmentID != "" {
		// A reconnect or downgrade must never turn an old grant into an
		// ordinary wake request on a new socket.
		if c.reserved[assignmentID] != mac {
			c.mu.Unlock()
			return result, ErrRouterOffline
		}
		msg["assignment_id"] = assignmentID
	}
	c.pending[id] = waiter
	c.mu.Unlock()
	defer func() {
		c.mu.Lock()
		delete(c.pending, id)
		c.mu.Unlock()
	}()
	if err := c.send(msg); err != nil {
		_ = c.conn.Close()
		return result, ErrRouterOffline
	}
	select {
	case msg := <-waiter:
		if msg.Status != "sent" || msg.PacketsSent < 1 {
			return result, ErrWakeFailed
		}
		return RouterWakeResult{id, c.id, mac, msg.Status, msg.PacketsSent}, nil
	case <-c.done:
		return result, ErrRouterOffline
	case <-ctx.Done():
		return result, ctx.Err()
	}
}

// WakeRouters prefers a current match. If the PC has aged out of every online
// snapshot, dispatch to all online candidates and accept the first success.
func (h *Hub) WakeRouters(ctx context.Context, candidates map[string]store.WakeCandidate, mac string) (RouterWakeResult, error) {
	h.routerMu.RLock()
	var clients []*routerClient
	for id, candidate := range candidates {
		if c := h.routers[id]; c != nil {
			if candidate.AssignmentID != "" {
				clients = []*routerClient{c}
				break
			}
			if candidate.Known {
				clients = []*routerClient{c}
			} else if len(clients) == 0 || !candidates[clients[0].id].Known {
				clients = append(clients, c)
			}
		}
	}
	h.routerMu.RUnlock()
	if len(clients) == 0 {
		return RouterWakeResult{}, ErrRouterOffline
	}
	if len(clients) == 1 {
		return clients[0].wake(ctx, mac, candidates[clients[0].id].AssignmentID)
	}
	type response struct {
		result RouterWakeResult
		err    error
	}
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	responses := make(chan response, len(clients))
	for _, client := range clients {
		go func() {
			result, err := client.wake(ctx, mac, "")
			responses <- response{result, err}
		}()
	}
	var lastErr error
	for range clients {
		r := <-responses
		if r.err == nil {
			return r.result, nil
		}
		lastErr = r.err
	}
	return RouterWakeResult{}, lastErr
}
