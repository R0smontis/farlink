package signal

import (
	"encoding/json"
	"strconv"
	"strings"
	"sync"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
)

const (
	displayInviteMaxAge     = 30
	displayInviteFutureSkew = 5
)

func displayInviteFresh(ts, now int64) bool {
	return ts >= now-displayInviteMaxAge && ts <= now+displayInviteFutureSkew
}

// An empty nonce identifies the sender's cooldown. Keep both limits across WS reconnects.
type displayInviteKey struct {
	from, nonce string
}

type displayInviteLimiter struct {
	mu        sync.Mutex
	until     map[displayInviteKey]time.Time
	nextSweep time.Time
}

func (l *displayInviteLimiter) allow(from, nonce string, now time.Time) bool {
	l.mu.Lock()
	defer l.mu.Unlock()

	// Include the entire last valid Unix second even for a future-dated invite.
	const lifetime = (displayInviteMaxAge + displayInviteFutureSkew + 1) * time.Second
	if l.until == nil {
		l.until = make(map[displayInviteKey]time.Time)
	}
	if !now.Before(l.nextSweep) {
		for key, expires := range l.until {
			if !now.Before(expires) {
				delete(l.until, key)
			}
		}
		l.nextSweep = now.Add(lifetime)
	}
	sender := displayInviteKey{from: from}
	request := displayInviteKey{from: from, nonce: strings.ToLower(nonce)}
	if now.Before(l.until[sender]) || now.Before(l.until[request]) {
		return false
	}
	l.until[sender] = now.Add(time.Second)
	l.until[request] = now.Add(lifetime)
	return true
}

// A socket may have logged in again or been replaced since its first login.
func (h *Hub) displayInvitePeer(id, key string) *Client {
	h.mu.RLock()
	defer h.mu.RUnlock()
	c := h.clientsByID[id]
	if c == nil || h.clientsByPub[key] != c {
		return nil
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if !c.authenticated || c.closed || c.userID != id || c.publicKey != key {
		return nil
	}
	return c
}

func (h *Hub) handleDisplayInvite(c *Client, msg map[string]any) {
	from, to := asString(msg["from"]), asString(msg["to"])
	fromKey, toKey := asString(msg["from_key"]), asString(msg["to_key"])
	nonce, signature := asString(msg["nonce"]), asString(msg["signature"])
	seconds, ok := msg["time"].(float64)
	ts := int64(seconds)
	now := time.Now()
	if !ok || float64(ts) != seconds || !displayInviteFresh(ts, now.Unix()) ||
		!isHostIdentity(from) || !isHostIdentity(to) || from == to ||
		len(fromKey) != 64 || len(toKey) != 64 || len(nonce) != 64 || len(signature) != 128 {
		return
	}

	// Match canonical keys but preserve the exact signed strings on the wire.
	src, dst := strings.ToLower(fromKey), strings.ToLower(toKey)
	if !auth.IsLowerHex(dst, 32) || !auth.IsLowerHex(strings.ToLower(nonce), 32) ||
		h.displayInvitePeer(from, src) != c {
		return
	}
	transcript, err := json.Marshal([]string{
		"farlink.display-invite.v1", from, to, fromKey, toKey, nonce, strconv.FormatInt(ts, 10),
	})
	if err != nil || !auth.VerifyEd25519(src, transcript, strings.ToLower(signature)) {
		return
	}

	reply := func(status string) {
		_ = c.sendJSON(map[string]any{
			"type": "display_invite_result", "nonce": nonce, "to": to, "status": status,
		})
	}
	if !h.displayInvites.allow(from, nonce, now) {
		reply("rate_limited")
		return
	}
	// Never disclose target presence before checking both current bindings.
	trusted, err := h.store.TrustedDevicePair(from, src, to, dst)
	if err != nil || !trusted {
		reply("unavailable")
		return
	}
	target := h.displayInvitePeer(to, dst)
	if target == nil {
		reply("offline")
		return
	}
	payload, err := json.Marshal(map[string]any{
		"type": "display_invite", "from": from, "to": to, "from_key": fromKey, "to_key": toKey,
		"nonce": nonce, "time": ts, "signature": signature,
	})
	if err != nil {
		reply("unavailable")
		return
	}

	// Another write may have blocked while a peer reconnected or changed identity.
	// Recheck after acquiring the writer, without holding the hub lock during I/O.
	target.writeMu.Lock()
	status := "unavailable"
	if displayInviteFresh(ts, time.Now().Unix()) && h.displayInvitePeer(from, src) == c {
		status = "offline"
		if h.displayInvitePeer(to, dst) == target && target.writeRawLocked(payload) == nil {
			status = "sent"
		}
	}
	target.writeMu.Unlock()
	reply(status)
}
