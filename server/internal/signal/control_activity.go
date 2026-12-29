package signal

import (
	"encoding/json"
	"strconv"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
)

const maxControlRows = 32

// A report describes admitted viewers, not signaling joins. In particular,
// a file transfer, an unanswered request and a failed login are not viewers.
// Do not store any reports, names, connection addresses or transport tickets.
func (h *Hub) controlPeer(id, key string) *Client {
	if !isHostIdentity(id) || !auth.IsLowerHex(key, 32) {
		return nil
	}
	c := h.displayInvitePeer(id, key)
	if c == nil {
		return nil
	}
	c.mu.RLock()
	defer c.mu.RUnlock()
	if !c.deviceProof || c.accountUserID == 0 || c.userID != id || c.publicKey != key || c.closed {
		return nil
	}
	return c
}

// Reconstruct on an allowlist. An observer can resolve a device label only
// from its own account list. Unverified controllers stay anonymous.
func activityRows(value any, members map[string]bool, host string) ([]map[string]any, bool) {
	raw, ok := value.([]any)
	if !ok || len(raw) > maxControlRows {
		return nil, false
	}
	rows := make([]map[string]any, 0, len(raw))
	seen := make(map[string]bool, len(raw))
	for _, item := range raw {
		row, ok := item.(map[string]any)
		handle := asString(row["handle"])
		elapsed, numeric := row["elapsed_seconds"].(float64)
		watch, valid := row["watch_only"].(bool)
		if !ok || !auth.IsLowerHex(handle, 32) || seen[handle] || !numeric || elapsed < 0 || elapsed > 315360000 || float64(int64(elapsed)) != elapsed || !valid {
			return nil, false
		}
		seen[handle] = true
		controller := asString(row["device_id"])
		if !members[controller] || controller == host {
			controller = ""
		}
		rows = append(rows, map[string]any{"handle": handle, "device_id": controller, "elapsed_seconds": int64(elapsed), "watch_only": watch, "pending": asBool(row["pending"]), "can_disconnect": asBool(row["can_disconnect"])})
	}
	return rows, true
}

func (h *Hub) handleControlActivity(c *Client, msg map[string]any) {
	id, key, _, _, _, _, uid := c.identity()
	if h.controlPeer(id, key) != c {
		return
	}
	now := time.Now()
	c.mu.Lock()
	if now.Before(c.nextControlReport) {
		c.mu.Unlock()
		return
	}
	c.nextControlReport = now.Add(150 * time.Millisecond)
	c.mu.Unlock()

	bindings, err := h.store.ControlBindings(uid)
	if err != nil || bindings[id].Key != key {
		return
	}
	members := make(map[string]bool, len(bindings))
	for peer := range bindings {
		members[peer] = true
	}
	rows, ok := activityRows(msg["sessions"], members, id)
	if !ok {
		return
	}
	for recipient, binding := range bindings {
		if recipient == id {
			continue
		}
		target := h.controlPeer(recipient, binding.Key)
		if target == nil {
			continue
		}
		// A waiting handoff is visible only to its own controller. It does
		// not count as another controller or give others a target to kick.
		visible := make([]map[string]any, 0, len(rows))
		for _, row := range rows {
			if row["pending"] == true && row["device_id"] != recipient {
				continue
			}
			visible = append(visible, row)
		}
		payload, err := json.Marshal(map[string]any{
			"type": "account_control_activity", "host_id": id, "host_key": key,
			"to": recipient, "to_key": binding.Key, "sessions": visible,
			"can_manage": len(rows) > 0 && bindings[id].Trusted && binding.Trusted && asBool(msg["can_manage"]),
		})
		if err != nil {
			return
		}
		// Don't enqueue account traffic into a replaced socket. A failed or
		// delayed update is repaired by the next live host heartbeat.
		target.writeMu.Lock()
		if time.Since(now) < 3*time.Second && h.controlPeer(id, key) == c && h.controlPeer(recipient, binding.Key) == target {
			_, _, _, _, _, _, srcUser := c.identity()
			_, _, _, _, _, _, dstUser := target.identity()
			if srcUser == uid && dstUser == uid {
				_ = target.writeRawLocked(payload)
			}
		}
		target.writeMu.Unlock()
	}
}

// An end request names exactly the admissions the user saw. Never forward a
// wildcard, a MiniRTC ticket, a peer-supplied account ID or an arbitrary action.
func (h *Hub) handleControlDisconnect(c *Client, msg map[string]any) {
	from, to := asString(msg["from"]), asString(msg["to"])
	src, dst := asString(msg["from_key"]), asString(msg["to_key"])
	nonce, sig := asString(msg["nonce"]), asString(msg["signature"])
	raw, ok := msg["handles"].([]any)
	sec, number := msg["time"].(float64)
	ts := int64(sec)
	now := time.Now()
	if !ok || len(raw) == 0 || len(raw) > maxControlRows || !number || float64(ts) != sec ||
		!displayInviteFresh(ts, now.Unix()) || from == to || !isHostIdentity(to) || !auth.IsLowerHex(dst, 32) ||
		!auth.IsLowerHex(nonce, 32) || !auth.IsLowerHex(sig, 64) || h.controlPeer(from, src) != c {
		return
	}
	handles := make([]string, 0, len(raw))
	seen := make(map[string]bool, len(raw))
	for _, v := range raw {
		id := asString(v)
		if !auth.IsLowerHex(id, 32) || seen[id] {
			return
		}
		seen[id] = true
		handles = append(handles, id)
	}
	parts := []string{"farlink.control-disconnect.v1", from, to, src, dst, nonce, strconv.FormatInt(ts, 10)}
	pending := asString(msg["takeover"])
	if _, exists := msg["takeover"]; exists {
		if !auth.IsLowerHex(pending, 32) || seen[pending] {
			return
		}
		parts[0] = "farlink.control-takeover.v1"
		parts = append(parts, pending)
	}
	transcript, _ := json.Marshal(append(parts, handles...))
	if !auth.VerifyEd25519(src, transcript, sig) {
		return
	}
	target := h.controlPeer(to, dst)
	if target == nil {
		return
	}
	payload := map[string]any{"type": "control_disconnect", "from": from, "to": to, "from_key": src, "to_key": dst, "nonce": nonce, "signature": sig, "time": ts, "handles": handles}
	if pending != "" {
		_, _, _, _, _, _, uid := c.identity()
		policy, err := h.store.ControlPolicy(uid)
		if err != nil || policy.AllowMultiControl {
			return
		}
		payload["takeover"] = pending
	}
	if !h.controlEnds.allow(from, nonce, now) {
		return
	}
	data, _ := json.Marshal(payload)
	target.writeMu.Lock()
	defer target.writeMu.Unlock()
	trusted, err := h.store.TrustedDevicePair(from, src, to, dst)
	if err == nil && trusted && displayInviteFresh(ts, time.Now().Unix()) && h.controlPeer(from, src) == c && h.controlPeer(to, dst) == target {
		_ = target.writeRawLocked(data)
	}
}
