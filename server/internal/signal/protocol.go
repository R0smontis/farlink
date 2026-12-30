package signal

import (
	"encoding/json"
	"errors"
	"net"
	"net/http"
	"strings"
	"time"

	"github.com/gorilla/websocket"

	"github.com/R0smontis/farlink/server/internal/auth"
	"github.com/R0smontis/farlink/server/internal/store"
)

// ServeWS upgrades an HTTP connection to WebSocket and handles all crossdesk-server
// compatible signaling messages plus Presence v2 and Account real-time events.
func (h *Hub) ServeWS(w http.ResponseWriter, r *http.Request) {
	conn, err := h.upgrader.Upgrade(w, r, nil)
	if err != nil {
		return
	}
	remoteIP := r.RemoteAddr
	if host, _, splitErr := net.SplitHostPort(r.RemoteAddr); splitErr == nil {
		remoteIP = host
	}
	client := &Client{
		hub:        h,
		conn:       conn,
		remoteAddr: remoteIP,
	}

	hbTimeout := h.cfg.HeartbeatTimeout()
	_ = conn.SetReadDeadline(time.Now().Add(hbTimeout))
	conn.SetReadLimit(512 * 1024)

	// RFC 6455 Ping/Pong: MiniRTC sends PING every 3s with monotonic decimal payload
	// and strictly requires PONG echoing the exact payload.
	conn.SetPingHandler(func(appData string) error {
		_ = conn.SetReadDeadline(time.Now().Add(hbTimeout))
		client.writeMu.Lock()
		defer client.writeMu.Unlock()
		return conn.WriteControl(websocket.PongMessage, []byte(appData), time.Now().Add(5*time.Second))
	})
	conn.SetPongHandler(func(appData string) error {
		_ = conn.SetReadDeadline(time.Now().Add(hbTimeout))
		return nil
	})

	defer func() {
		h.unregisterClient(client)
		_ = conn.Close()
	}()

	for {
		msgType, data, err := conn.ReadMessage()
		if err != nil {
			return
		}
		_ = conn.SetReadDeadline(time.Now().Add(hbTimeout))
		if msgType != websocket.TextMessage {
			continue
		}
		var msg map[string]any
		if err := json.Unmarshal(data, &msg); err != nil {
			continue
		}
		typeName, _ := msg["type"].(string)
		if typeName == "" {
			continue
		}
		h.dispatch(client, typeName, msg)
	}
}

func (h *Hub) dispatch(c *Client, typeName string, msg map[string]any) {
	if typeName == "login" {
		h.handleLogin(c, msg)
		return
	}
	c.mu.RLock()
	authed := c.authenticated
	c.mu.RUnlock()
	if !authed {
		_ = c.sendJSON(map[string]any{
			"type":       "user_join_transmission",
			"status":     "failed",
			"error_code": "NOT_AUTHENTICATED",
			"reason":     "Not authenticated",
		})
		return
	}

	switch typeName {
	case "client_info":
		h.handleClientInfo(c, msg)
	case "change_password":
		h.handleChangePassword(c, msg)
	case "recent_connections_presence":
		h.handlePresenceRequest(c, msg)
	case "presence_subscribe":
		h.handlePresenceSubscribe(c, msg)
	case "presence_unsubscribe":
		h.handlePresenceUnsubscribe(c, msg)
	case "control_activity":
		h.handleControlActivity(c, msg)
	case "control_disconnect":
		h.handleControlDisconnect(c, msg)
	case "display_invite":
		h.handleDisplayInvite(c, msg)
	case "join_transmission":
		h.handleJoinTransmission(c, msg)
	case "user_leave_transmission":
		h.handleLeaveTransmission(c, msg)
	case "disconnect_peer", "disconnect_session":
		h.handleDisconnectPeer(c, msg)
	case "offer", "answer", "new_candidate", "new_candidate_mid":
		h.handleRelay(c, typeName, msg)
	case "session_report":
		h.handleSessionReport(c, msg)
	case "session_route":
		h.handleSessionRoute(c, msg)
	}
}

func asInt(v any) int {
	switch n := v.(type) {
	case float64:
		return int(n)
	case int:
		return n
	case int64:
		return int(n)
	default:
		return 0
	}
}

func asString(v any) string {
	s, _ := v.(string)
	return s
}

func asBool(v any) bool {
	b, _ := v.(bool)
	return b
}

func splitIDPassword(raw string) (id, password string, hasAt bool) {
	idx := strings.IndexByte(raw, '@')
	if idx < 0 {
		return raw, "", false
	}
	return raw[:idx], raw[idx+1:], true
}

func serverCapabilities() []string {
	return []string{"presence_v2", "account_sync_v1", "auto_mesh_v1", "router_wol_v1", "router_wake_assignment_v1", "display_invite_v1", "control_activity_v1"}
}

func (h *Hub) handleLogin(c *Client, msg map[string]any) {
	now := time.Now()
	iceVer := asInt(msg["ice_config_version"])
	resumeVer := asInt(msg["session_resume_version"])
	rawUserID := asString(msg["user_id"])

	// Branch 1: Desktop Ed25519 Device-Key v1 challenge-response
	if dkRaw, ok := msg["device_key"].(map[string]any); ok {
		h.handleDeviceKeyLogin(c, rawUserID, dkRaw, iceVer, resumeVer, now)
		return
	}

	// Branch 2: Non-Device-Key login (controller C-id, cli, mobile, reconnect_token, password)
	id, password, hasAt := splitIDPassword(rawUserID)
	reconnectVer := asInt(msg["reconnect_version"])
	reconnectToken := asString(msg["reconnect_token"])

	// Ephemeral controller peer ("C-...") or CLI ("cli")
	if strings.HasPrefix(id, "C-") || id == "cli" || strings.HasPrefix(id, "cli-") {
		assigned := id
		if assigned == "cli" {
			suffix, err := auth.RandomHex(4)
			if err != nil {
				_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
				return
			}
			assigned = "cli-" + suffix
		}
		h.registerClient(c, assigned, "", iceVer, resumeVer)
		resp := map[string]any{
			"type":             "login",
			"status":           "success",
			"user_id":          assigned,
			"capabilities":     serverCapabilities(),
			"presence_version": 2,
			"account_api":      true,
		}
		if iceVer == 1 {
			resp["ice_config_version"] = 1
		} else if _, legacy := auth.BuildIceConfig(h.cfg, assigned, now); legacy != nil {
			resp["turn"] = legacy
		}
		_ = c.sendJSON(resp)
		return
	}

	// Empty user_id -> allocate fresh 9-digit@password
	if id == "" {
		assignedID, plainPwd, err := h.store.AllocateDevice("", now)
		if err != nil {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		h.registerClient(c, assignedID, "", iceVer, resumeVer)
		resp := map[string]any{
			"type":             "login",
			"status":           "success",
			"user_id":          assignedID + "@" + plainPwd,
			"capabilities":     serverCapabilities(),
			"presence_version": 2,
			"account_api":      true,
		}
		if iceVer == 1 {
			resp["ice_config_version"] = 1
		} else if _, legacy := auth.BuildIceConfig(h.cfg, assignedID, now); legacy != nil {
			resp["turn"] = legacy
		}
		if reconnectVer == 1 {
			if tok, exp, err := h.store.IssueReconnectToken(assignedID, h.cfg.ReconnectTokenTTLSec, now); err == nil {
				resp["reconnect_version"] = 1
				resp["reconnect_token"] = tok
				resp["reconnect_expires_at"] = exp
			}
		}
		_ = c.sendJSON(resp)
		return
	}

	// Reconnect token login (no @password)
	if !hasAt && reconnectVer == 1 && reconnectToken != "" {
		exp, ok := h.store.ValidateReconnectToken(id, reconnectToken, now)
		if !ok {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		dev, err := h.store.GetDevice(id)
		if err != nil {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		_ = h.store.TouchDevice(id, now)
		h.registerClient(c, id, dev.PublicKey, iceVer, resumeVer)
		resp := map[string]any{
			"type":                 "login",
			"status":               "success",
			"user_id":              id,
			"reconnect_version":    1,
			"reconnect_expires_at": exp,
			"reconnected":          true,
			"capabilities":         serverCapabilities(),
			"presence_version":     2,
			"account_api":          true,
		}
		if iceVer == 1 {
			resp["ice_config_version"] = 1
		} else if _, legacy := auth.BuildIceConfig(h.cfg, id, now); legacy != nil {
			resp["turn"] = legacy
		}
		_ = c.sendJSON(resp)
		return
	}

	// Password login for a 9-digit host identity
	if !hasAt || !isHostIdentity(id) || !auth.ValidDevicePassword(password) {
		_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
		return
	}
	dev, err := h.store.GetDevice(id)
	if errors.Is(err, store.ErrNotFound) {
		if err := h.store.RegisterDevice(id, password, "", now); err != nil {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		dev, _ = h.store.GetDevice(id)
	} else if err != nil || !auth.VerifyPassword(password, dev.PasswordHash) {
		_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
		return
	}
	_ = h.store.TouchDevice(id, now)
	pub := ""
	if dev != nil {
		pub = dev.PublicKey
	}
	h.registerClient(c, id, pub, iceVer, resumeVer)
	resp := map[string]any{
		"type":             "login",
		"status":           "success",
		"user_id":          id,
		"capabilities":     serverCapabilities(),
		"presence_version": 2,
		"account_api":      true,
	}
	if iceVer == 1 {
		resp["ice_config_version"] = 1
	} else if _, legacy := auth.BuildIceConfig(h.cfg, id, now); legacy != nil {
		resp["turn"] = legacy
	}
	if reconnectVer == 1 {
		if tok, exp, err := h.store.IssueReconnectToken(id, h.cfg.ReconnectTokenTTLSec, now); err == nil {
			resp["reconnect_version"] = 1
			resp["reconnect_token"] = tok
			resp["reconnect_expires_at"] = exp
		}
	}
	_ = c.sendJSON(resp)
}

func (h *Hub) handleDeviceKeyLogin(c *Client, rawUserID string, dk map[string]any, iceVer, resumeVer int, now time.Time) {
	if asInt(dk["version"]) != 1 {
		_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
		return
	}
	pubKey := asString(dk["public_key"])
	if !auth.IsLowerHex(pubKey, 32) {
		_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
		return
	}
	nonce := asString(dk["nonce"])
	sig := asString(dk["signature"])

	// Step 1: Issue challenge
	if nonce == "" && sig == "" {
		id, _, hasAt := splitIDPassword(rawUserID)
		if hasAt {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		if id != "" && !isHostIdentity(id) && !strings.HasPrefix(id, "C-") {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}

		passwordRequired := false
		if isHostIdentity(id) {
			dev, err := h.store.GetDevice(id)
			if err == nil {
				// Existing device: require password only when migrating or key differs.
				if dev.PublicKey == "" || dev.PublicKey != pubKey {
					passwordRequired = true
				}
			} else if errors.Is(err, store.ErrNotFound) {
				// First time this server sees an existing cached ID -> require password once so
				// we can store its password hash alongside its Ed25519 public key.
				passwordRequired = true
			}
		}

		freshNonce, err := auth.RandomHex(32)
		if err != nil {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		c.mu.Lock()
		c.challenge = &pendingChallenge{
			InitialUserID:    id,
			PublicKey:        pubKey,
			Nonce:            freshNonce,
			PasswordRequired: passwordRequired,
		}
		c.mu.Unlock()

		_ = c.sendJSON(map[string]any{
			"type":               "login_challenge",
			"device_key_version": 1,
			"user_id":            id,
			"nonce":              freshNonce,
			"password_required":  passwordRequired,
		})
		return
	}

	// Step 2: Verify signed challenge
	c.mu.Lock()
	ch := c.challenge
	c.challenge = nil
	c.mu.Unlock()

	id, password, hasAt := splitIDPassword(rawUserID)
	if ch == nil || ch.PublicKey != pubKey || ch.Nonce != nonce || ch.InitialUserID != id {
		_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
		return
	}
	if !auth.VerifyDeviceLogin(id, pubKey, nonce, sig) {
		_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
		return
	}

	// Controller peer using device_key
	if strings.HasPrefix(id, "C-") {
		h.registerClient(c, id, pubKey, iceVer, resumeVer)
		resp := map[string]any{
			"type":               "login",
			"status":             "success",
			"user_id":            id,
			"device_key_version": 1,
			"capabilities":       serverCapabilities(),
			"presence_version":   2,
			"account_api":        true,
		}
		if iceVer == 1 {
			resp["ice_config_version"] = 1
		}
		_ = c.sendJSON(resp)
		return
	}

	// Empty user_id -> allocate or recover existing ID for this Ed25519 key
	if id == "" {
		existing, err := h.store.GetDeviceByPublicKey(pubKey)
		var assignedID, plainPwd string
		if err == nil && existing != nil {
			plainPwd, err = auth.RandomDevicePassword()
			if err != nil || h.store.UpdateDevicePassword(existing.DeviceID, plainPwd, now) != nil {
				_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
				return
			}
			assignedID = existing.DeviceID
		} else {
			assignedID, plainPwd, err = h.store.AllocateDevice(pubKey, now)
			if err != nil {
				_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
				return
			}
		}
		h.registerIdentity(c, assignedID, pubKey, iceVer, resumeVer, true)
		resp := map[string]any{
			"type":               "login",
			"status":             "success",
			"user_id":            assignedID + "@" + plainPwd,
			"device_key_version": 1,
			"capabilities":       serverCapabilities(),
			"presence_version":   2,
			"account_api":        true,
		}
		if iceVer == 1 {
			resp["ice_config_version"] = 1
		}
		_ = c.sendJSON(resp)
		return
	}

	// Existing or migrating 9-digit host identity
	if !isHostIdentity(id) {
		_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
		return
	}
	dev, err := h.store.GetDevice(id)
	if ch.PasswordRequired {
		if !hasAt || !auth.ValidDevicePassword(password) {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		if errors.Is(err, store.ErrNotFound) {
			if regErr := h.store.RegisterDevice(id, password, pubKey, now); regErr != nil {
				_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
				return
			}
		} else if err != nil || !auth.VerifyPassword(password, dev.PasswordHash) {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		} else {
			removed, bindErr := h.store.BindDevicePublicKey(id, pubKey, now)
			if bindErr != nil {
				_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
				return
			}
			for _, old := range removed {
				h.NotifyDeviceUnbound(old, "key_changed", "")
			}
		}
	} else {
		if err != nil || dev.PublicKey != pubKey {
			_ = c.sendJSON(map[string]any{"type": "login", "status": "fail"})
			return
		}
		_ = h.store.TouchDevice(id, now)
	}

	h.registerIdentity(c, id, pubKey, iceVer, resumeVer, true)
	resp := map[string]any{
		"type":               "login",
		"status":             "success",
		"user_id":            id,
		"device_key_version": 1,
		"capabilities":       serverCapabilities(),
		"presence_version":   2,
		"account_api":        true,
	}
	if iceVer == 1 {
		resp["ice_config_version"] = 1
	} else if _, legacy := auth.BuildIceConfig(h.cfg, id, now); legacy != nil {
		resp["turn"] = legacy
	}
	_ = c.sendJSON(resp)
}

func (h *Hub) handleClientInfo(c *Client, msg map[string]any) {
	platform := strings.TrimSpace(asString(msg["platform"]))
	version := strings.TrimSpace(asString(msg["version"]))
	trustAuthVer := asInt(msg["trust_auth_version"])
	c.mu.Lock()
	c.platform = platform
	c.version = version
	if trustAuthVer > 0 {
		c.trustAuthVersion = trustAuthVer
	}
	uid := c.userID
	c.mu.Unlock()
	if isHostIdentity(uid) {
		_ = h.store.UpdateDeviceClientInfo(uid, platform, version, time.Now())
	}
}

func (h *Hub) handleChangePassword(c *Client, msg map[string]any) {
	reqID := asString(msg["request_id"])
	newPwd := asString(msg["new_password"])
	uid, _, _, _, _, _, _ := c.identity()
	if !isHostIdentity(uid) || !auth.ValidDevicePassword(newPwd) {
		_ = c.sendJSON(map[string]any{
			"type":       "change_password",
			"request_id": reqID,
			"user_id":    uid,
			"status":     "fail",
			"reason":     "Invalid password format",
		})
		return
	}
	if err := h.store.UpdateDevicePassword(uid, newPwd, time.Now()); err != nil {
		_ = c.sendJSON(map[string]any{
			"type":       "change_password",
			"request_id": reqID,
			"user_id":    uid,
			"status":     "fail",
			"reason":     "Failed to update password",
		})
		return
	}
	_ = c.sendJSON(map[string]any{
		"type":       "change_password",
		"request_id": reqID,
		"user_id":    uid,
		"status":     "success",
	})
}

func (h *Hub) extractDeviceList(msg map[string]any) []string {
	raw, ok := msg["devices"].([]any)
	if !ok {
		return nil
	}
	out := make([]string, 0, len(raw))
	seen := make(map[string]struct{}, len(raw))
	for _, item := range raw {
		id := strings.TrimSpace(asString(item))
		if id == "" {
			continue
		}
		if _, dup := seen[id]; !dup {
			seen[id] = struct{}{}
			out = append(out, id)
		}
	}
	return out
}

func (h *Hub) buildPresenceEntries(devices []string) []map[string]any {
	entries := make([]map[string]any, 0, len(devices))
	for _, id := range devices {
		online, platform, version := h.OnlineDeviceMeta(id)
		var lastSeen int64
		if !online {
			if dev, err := h.store.GetDevice(id); err == nil {
				lastSeen = dev.LastSeen
				if platform == "" {
					platform = dev.Platform
				}
				if version == "" {
					version = dev.Version
				}
			}
		} else {
			lastSeen = time.Now().Unix()
		}
		row := map[string]any{
			"id":     id,
			"online": online,
		}
		if lastSeen > 0 {
			row["last_seen"] = lastSeen
		}
		if platform != "" {
			row["platform"] = platform
		}
		if version != "" {
			row["version"] = version
		}
		entries = append(entries, row)
	}
	return entries
}

func (h *Hub) handlePresenceRequest(c *Client, msg map[string]any) {
	devices := h.extractDeviceList(msg)
	subscribe := asBool(msg["subscribe"])
	if subscribe {
		h.setSubscriptions(c, devices, true)
	}
	_ = c.sendJSON(map[string]any{
		"type":    "presence",
		"devices": h.buildPresenceEntries(devices),
	})
}

func (h *Hub) handlePresenceSubscribe(c *Client, msg map[string]any) {
	devices := h.extractDeviceList(msg)
	h.setSubscriptions(c, devices, false)
	_ = c.sendJSON(map[string]any{
		"type":    "presence",
		"devices": h.buildPresenceEntries(devices),
	})
}

func (h *Hub) handlePresenceUnsubscribe(c *Client, msg map[string]any) {
	devices := h.extractDeviceList(msg)
	h.removeSubscriptions(c, devices)
}

// Keep STUN discovery (including the Coturn host as the default STUN server)
// available to direct-only peers. Legacy direct-only clients receive no TURN
// credentials; modern peers advertising punch_bootstrap receive ephemeral TURN
// credentials solely for silent UDP hole-punch coordination (punch_only_relay).
func (h *Hub) attachSessionICE(msg map[string]any, id string, version int, directOnly bool, punchBootstrap bool, now time.Time) {
	cfg := h.cfg
	delete(msg, "turn")
	delete(msg, "ice")
	if directOnly {
		msg["direct_only"] = true
		if punchBootstrap {
			msg["punch_bootstrap"] = true
		} else {
			cfg.TurnSecret = ""
		}
	}
	ice, legacy := auth.BuildIceConfig(cfg, id, now, h.stun6.urls(now)...)
	if version == 1 {
		msg["ice"] = ice
	} else if legacy != nil {
		msg["turn"] = legacy
	}
}

func (h *Hub) handleJoinTransmission(c *Client, msg map[string]any) {
	now := time.Now()
	guestID, guestPubKey, _, _, _, guestResumeVer, _ := c.identity()
	rawTarget := asString(msg["transmission_id"])
	hostID, password, _ := splitIDPassword(rawTarget)

	sendFail := func(errCode, reason string, retryAfter int) {
		payload := map[string]any{
			"type":            "user_join_transmission",
			"status":          "failed",
			"transmission_id": hostID,
			"reason":          reason,
		}
		if errCode != "" {
			payload["error_code"] = errCode
		}
		if retryAfter > 0 {
			payload["retry_after"] = retryAfter
		}
		_ = c.sendJSON(payload)
	}

	if hostID == "" {
		sendFail("", "No such transmission id", 0)
		return
	}

	limitKey := c.remoteAddr + "|" + hostID
	if allowed, retryAfter := h.limiter.Check(limitKey, now); !allowed {
		sendFail("AUTHENTICATION_THROTTLED", "Too many authentication attempts", retryAfter)
		return
	}

	dev, err := h.store.GetDevice(hostID)
	if errors.Is(err, store.ErrNotFound) {
		sendFail("", "No such transmission id", 0)
		return
	}
	if err != nil {
		sendFail("CREDENTIAL_SERVICE_BUSY", "Credential service busy", 5)
		return
	}

	h.mu.RLock()
	hostClient, hostOnline := h.clientsByID[hostID]
	h.mu.RUnlock()
	if !hostOnline || hostClient == nil {
		sendFail("REMOTE_UNAVAILABLE", "Remote unavailable", 0)
		return
	}

	hostTrustAuthVer := hostClient.trustAuthVer()
	passwordless := false
	if password == "" {
		if guestPubKey != "" && hostTrustAuthVer >= 1 {
			passwordless = true
		} else {
			sendFail("PASSWORD_REQUIRED", "Password required", 0)
			return
		}
	} else if !auth.VerifyPassword(password, dev.PasswordHash) {
		retryAfter := h.limiter.RecordFailure(limitKey, now)
		if retryAfter > 0 {
			sendFail("AUTHENTICATION_THROTTLED", "Too many authentication attempts", retryAfter)
			return
		}
		sendFail("AUTHENTICATION_FAILED", "Incorrect password", 0)
		return
	}
	h.limiter.Reset(limitKey)

	_, _, _, _, hostIceVer, hostResumeVer, _ := hostClient.identity()
	routeGen, routeErr := auth.RandomHex(16)
	ticketToken, ticketErr := auth.RandomHex(32)
	if routeErr != nil || ticketErr != nil {
		sendFail("SESSION_UNAVAILABLE", "Cannot create session", 0)
		return
	}
	sKey := sessionKey(hostID, guestID)
	directOnly := asBool(msg["direct_only"])
	punchBootstrap := directOnly && asBool(msg["punch_bootstrap"])

	h.mu.Lock()
	h.routeGen[sKey] = routeGen
	h.sessions[sKey] = &activeSession{
		TransmissionID:  hostID,
		HostID:          hostID,
		GuestID:         guestID,
		Token:           ticketToken,
		RouteGeneration: routeGen,
		DirectOnly:      directOnly,
		PunchBootstrap:  punchBootstrap,
		Alive:           false,
		UpdatedAt:       now,
	}
	h.mu.Unlock()

	// Send session_ticket before SDP when client advertised session_resume_version >= 1
	ticket := map[string]any{
		"type":             "session_ticket",
		"transmission_id":  hostID,
		"host_id":          hostID,
		"guest_id":         guestID,
		"token":            ticketToken,
		"route_generation": routeGen,
	}
	if hostResumeVer >= 1 {
		_ = hostClient.sendJSON(ticket)
	}
	if guestResumeVer >= 1 {
		_ = c.sendJSON(ticket)
	}

	if passwordless {
		_ = hostClient.sendJSON(map[string]any{
			"type":            "trust_auth_required",
			"transmission_id": hostID,
			"user_id":         guestID,
		})
	}
	joinNotice := map[string]any{
		"type":             "user_join_transmission",
		"status":           "success",
		"transmission_id":  hostID,
		"user_id":          guestID,
		"route_generation": routeGen,
	}
	if passwordless {
		joinNotice["trust_auth_required"] = true
	}
	h.attachSessionICE(joinNotice, hostID, hostIceVer, directOnly, punchBootstrap, now)
	_ = hostClient.sendJSON(joinNotice)
}

func (h *Hub) handleRelay(c *Client, typeName string, msg map[string]any) {
	senderID, _, _, _, _, _, _ := c.identity()
	targetID := asString(msg["remote_user_id"])
	transmissionID := asString(msg["transmission_id"])
	if targetID == "" {
		return
	}

	h.mu.RLock()
	target, ok := h.clientsByID[targetID]
	key := sessionKey(transmissionID, targetID)
	if h.routeGen[key] == "" {
		key = sessionKey(senderID, targetID)
	}
	routeGen := h.routeGen[key]
	session := h.sessions[key]
	directOnly := session != nil && session.DirectOnly
	punchBootstrap := session != nil && session.PunchBootstrap
	h.mu.RUnlock()
	if !ok || target == nil {
		return
	}

	out := make(map[string]any, len(msg)+2)
	for k, v := range msg {
		out[k] = v
	}
	// Recipient reads j["remote_user_id"] as the sender's ID.
	out["remote_user_id"] = senderID
	delete(out, "user_id")

	if typeName == "offer" {
		_, _, _, _, targetIceVer, _, _ := target.identity()
		if routeGen != "" {
			out["route_generation"] = routeGen
		}
		// Older hosts may omit the flag. A viewer's join still governs this offer.
		effDirect := directOnly || asBool(msg["direct_only"])
		effBootstrap := effDirect && (punchBootstrap || asBool(msg["punch_bootstrap"]))
		h.attachSessionICE(out, targetID, targetIceVer, effDirect, effBootstrap, time.Now())
	}
	_ = target.sendJSON(out)
}

func (h *Hub) handleLeaveTransmission(c *Client, msg map[string]any) {
	senderID, _, _, _, _, _, _ := c.identity()
	transmissionID := asString(msg["transmission_id"])

	var targets []*Client
	h.mu.Lock()
	for key, sess := range h.sessions {
		if transmissionID != "" && sess.TransmissionID != transmissionID {
			continue
		}
		if sess.HostID == senderID {
			if peer, ok := h.clientsByID[sess.GuestID]; ok {
				targets = append(targets, peer)
			}
			delete(h.sessions, key)
			delete(h.routeGen, key)
		} else if sess.GuestID == senderID {
			if peer, ok := h.clientsByID[sess.HostID]; ok {
				targets = append(targets, peer)
			}
			delete(h.sessions, key)
			delete(h.routeGen, key)
		}
	}
	h.mu.Unlock()

	for _, t := range targets {
		_ = t.sendJSON(map[string]any{
			"type":    "user_leave_transmission",
			"user_id": senderID,
		})
	}
}

func (h *Hub) handleDisconnectPeer(c *Client, msg map[string]any) {
	senderID, _, _, _, _, _, _ := c.identity()
	remoteID := asString(msg["remote_user_id"])
	scoped := msg["type"] == "disconnect_session"
	generation := asString(msg["route_generation"])
	if remoteID == "" || (scoped && generation == "") {
		return
	}
	h.mu.Lock()
	key := sessionKey(senderID, remoteID)
	sess := h.sessions[key]
	if h.clientsByID[senderID] != c || sess == nil || sess.HostID != senderID ||
		sess.GuestID != remoteID || (scoped && sess.RouteGeneration != generation) {
		h.mu.Unlock()
		return
	}
	delete(h.sessions, key)
	delete(h.routeGen, key)
	target := h.clientsByID[remoteID]
	h.mu.Unlock()

	if target != nil {
		notice := map[string]any{"type": "user_leave_transmission", "user_id": senderID}
		if scoped {
			notice["type"] = "session_disconnected"
			notice["route_generation"] = generation
		}
		_ = target.sendJSON(notice)
	}
}

func (h *Hub) handleSessionReport(c *Client, msg map[string]any) {
	hostID := asString(msg["host_id"])
	guestID := asString(msg["guest_id"])
	token := asString(msg["token"])
	alive := asBool(msg["alive"])
	route := asString(msg["route"])
	senderID, _, _, _, _, _, _ := c.identity()
	if hostID == "" || guestID == "" || token == "" || (senderID != hostID && senderID != guestID) {
		return
	}
	key := sessionKey(hostID, guestID)
	h.mu.Lock()
	sess, ok := h.sessions[key]
	accepted := ok && h.clientsByID[senderID] == c && sess.Token == token
	if accepted {
		if alive {
			sess.Alive = true
			sess.Recovering = false
			if route != "" {
				sess.Route = route
			}
			sess.UpdatedAt = time.Now()
		} else {
			delete(h.sessions, key)
			delete(h.routeGen, key)
		}
	}
	h.mu.Unlock()

	if alive && accepted {
		_ = c.sendJSON(map[string]any{"type": "session_resumed"})
	}
}

func (h *Hub) handleSessionRoute(c *Client, msg map[string]any) {
	senderID, _, _, _, _, _, _ := c.identity()
	remoteID := asString(msg["remote_user_id"])
	route := asString(msg["route"])
	routeGen := asString(msg["route_generation"])
	if remoteID == "" || route == "" {
		return
	}
	h.mu.Lock()
	for _, key := range []string{sessionKey(senderID, remoteID), sessionKey(remoteID, senderID)} {
		if sess, ok := h.sessions[key]; ok {
			if routeGen == "" || sess.RouteGeneration == routeGen {
				sess.Route = route
				sess.UpdatedAt = time.Now()
			}
		}
	}
	h.mu.Unlock()
}
