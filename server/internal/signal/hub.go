package signal

import (
	"encoding/json"
	"net/http"
	"strings"
	"sync"
	"time"

	"github.com/gorilla/websocket"

	"github.com/R0smontis/farlink/server/internal/config"
	"github.com/R0smontis/farlink/server/internal/store"
)

type pendingChallenge struct {
	InitialUserID    string
	PublicKey        string
	Nonce            string
	PasswordRequired bool
}

// Client represents one live WebSocket connection to the signaling server.
type Client struct {
	hub        *Hub
	conn       *websocket.Conn
	remoteAddr string

	writeMu sync.Mutex

	mu                   sync.RWMutex
	authenticated        bool
	userID               string
	publicKey            string
	platform             string
	version              string
	iceConfigVersion     int
	sessionResumeVersion int
	trustAuthVersion     int
	accountUserID        int64 // >0 when this device's public key is bound to an account
	challenge            *pendingChallenge
	subscriptions        map[string]struct{}
	closed               bool
	// Only an actual device challenge proves possession of the bound key.
	// Legacy password and reconnect logins can carry the same public key.
	deviceProof       bool
	nextControlReport time.Time
}

func (c *Client) sendJSON(v any) error {
	data, err := json.Marshal(v)
	if err != nil {
		return err
	}
	return c.sendRaw(data)
}

func (c *Client) sendRaw(data []byte) error {
	c.writeMu.Lock()
	defer c.writeMu.Unlock()
	return c.writeRawLocked(data)
}

func (c *Client) writeRawLocked(data []byte) error {
	_ = c.conn.SetWriteDeadline(time.Now().Add(10 * time.Second))
	return c.conn.WriteMessage(websocket.TextMessage, data)
}

func (c *Client) identity() (userID, pubKey, platform, version string, iceVer, resumeVer int, acctUID int64) {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.userID, c.publicKey, c.platform, c.version, c.iceConfigVersion, c.sessionResumeVersion, c.accountUserID
}

func (c *Client) trustAuthVer() int {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.trustAuthVersion
}

type activeSession struct {
	TransmissionID  string
	HostID          string
	GuestID         string
	Token           string
	RouteGeneration string
	Route           string
	DirectOnly      bool
	PunchBootstrap  bool
	Alive           bool
	Recovering      bool
	UpdatedAt       time.Time
}

// StatsSnapshot matches crossdesk-server's GET /stats JSON contract.
type StatsSnapshot struct {
	ActiveConnectionCount     int    `json:"active_connection_count"`
	OnlineCLIClientCount      int    `json:"online_cli_client_count"`
	OnlineDeviceCount         int    `json:"online_device_count"`
	OnlineDurationSeconds     int64  `json:"online_duration_seconds"`
	OnlineMobileClientCount   int    `json:"online_mobile_client_count"`
	OnlinePCClientCount       int    `json:"online_pc_client_count"`
	OnlineWebClientCount      int    `json:"online_web_client_count"`
	RecoveringConnectionCount int    `json:"recovering_connection_count"`
	ServerVersion             string `json:"server_version"`
	SessionResumeVersion      int    `json:"session_resume_version"`
}

// Hub coordinates live WebSocket peers, Presence v1/v2 fanout, active sessions,
// and real-time account/Auto-Mesh notifications.
type Hub struct {
	cfg       config.Config
	store     *store.Store
	limiter   *AuthRateLimiter
	startedAt time.Time
	upgrader  websocket.Upgrader
	stun6     stun6Cache

	mu           sync.RWMutex
	clientsByID  map[string]*Client
	clientsByPub map[string]*Client
	// subscribers[targetDeviceID] -> set of watching *Client
	subscribers map[string]map[*Client]struct{}
	// sessions keyed by hostID + "|" + guestID
	sessions map[string]*activeSession
	// routeGenerations keyed by hostID + "|" + guestID
	routeGen map[string]string

	displayInvites displayInviteLimiter
	controlEnds    displayInviteLimiter

	routerMu sync.RWMutex
	routers  map[string]*routerClient
}

func NewHub(cfg config.Config, st *store.Store) *Hub {
	cfg.ApplyDefaults()
	return &Hub{
		cfg:       cfg,
		store:     st,
		limiter:   NewAuthRateLimiter(cfg.AuthMaxFailures, time.Duration(cfg.AuthWindowSec)*time.Second, time.Duration(cfg.AuthBlockSec)*time.Second),
		startedAt: time.Now(),
		upgrader: websocket.Upgrader{
			ReadBufferSize:  8192,
			WriteBufferSize: 8192,
			CheckOrigin:     func(r *http.Request) bool { return true },
		},
		clientsByID:  make(map[string]*Client),
		clientsByPub: make(map[string]*Client),
		subscribers:  make(map[string]map[*Client]struct{}),
		sessions:     make(map[string]*activeSession),
		routeGen:     make(map[string]string),
		routers:      make(map[string]*routerClient),
	}
}

func sessionKey(hostID, guestID string) string {
	return hostID + "|" + guestID
}

func (h *Hub) IsOnline(deviceID string) bool {
	h.mu.RLock()
	defer h.mu.RUnlock()
	_, ok := h.clientsByID[deviceID]
	return ok
}

func (h *Hub) OnlineDeviceMeta(deviceID string) (online bool, platform, version string) {
	h.mu.RLock()
	c, ok := h.clientsByID[deviceID]
	h.mu.RUnlock()
	if !ok {
		return false, "", ""
	}
	_, _, platform, version, _, _, _ = c.identity()
	return true, platform, version
}

func (h *Hub) registerClient(c *Client, userID, publicKey string, iceVer, resumeVer int) {
	h.registerIdentity(c, userID, publicKey, iceVer, resumeVer, false)
}

func (h *Hub) registerIdentity(c *Client, userID, publicKey string, iceVer, resumeVer int, proof bool) {
	c.mu.Lock()
	c.deviceProof = proof
	c.nextControlReport = time.Time{}
	c.authenticated = true
	c.userID = userID
	c.publicKey = publicKey
	c.iceConfigVersion = iceVer
	c.sessionResumeVersion = resumeVer
	c.accountUserID = 0
	c.challenge = nil
	c.mu.Unlock()

	var replaced *Client
	h.mu.Lock()
	if prev, ok := h.clientsByID[userID]; ok && prev != c {
		replaced = prev
	}
	h.clientsByID[userID] = c
	if publicKey != "" && isHostIdentity(userID) {
		h.clientsByPub[publicKey] = c
		h.refreshAccountBindingLocked(c, publicKey)
	}
	h.mu.Unlock()

	if replaced != nil {
		_ = replaced.conn.Close()
	}

	if isHostIdentity(userID) {
		h.broadcastPresence(userID, true, c)
	}
}

func (h *Hub) unregisterClient(c *Client) {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return
	}
	c.closed = true
	userID := c.userID
	pubKey := c.publicKey
	subs := c.subscriptions
	c.subscriptions = nil
	c.mu.Unlock()

	becameOffline := false
	h.mu.Lock()
	if userID != "" && h.clientsByID[userID] == c {
		delete(h.clientsByID, userID)
		becameOffline = true
	}
	if pubKey != "" && isHostIdentity(userID) && h.clientsByPub[pubKey] == c {
		delete(h.clientsByPub, pubKey)
	}
	for target := range subs {
		if set, ok := h.subscribers[target]; ok {
			delete(set, c)
			if len(set) == 0 {
				delete(h.subscribers, target)
			}
		}
	}
	// Clean up sessions where this peer disconnected abruptly (mark recovering if ticket exists).
	var peerDisconnects []struct {
		target *Client
		peerID string
	}
	if becameOffline {
		for key, sess := range h.sessions {
			if sess.HostID == userID || sess.GuestID == userID {
				if sess.Token != "" && sess.Alive {
					sess.Recovering = true
					sess.UpdatedAt = time.Now()
				} else {
					otherID := sess.GuestID
					if otherID == userID {
						otherID = sess.HostID
					}
					if other, ok := h.clientsByID[otherID]; ok {
						peerDisconnects = append(peerDisconnects, struct {
							target *Client
							peerID string
						}{other, userID})
					}
					delete(h.sessions, key)
					delete(h.routeGen, key)
				}
			}
		}
	}
	h.mu.Unlock()

	for _, pd := range peerDisconnects {
		_ = pd.target.sendJSON(map[string]any{
			"type":    "user_leave_transmission",
			"user_id": pd.peerID,
		})
	}
	if becameOffline && isHostIdentity(userID) {
		_ = h.store.TouchDevice(userID, time.Now())
		h.broadcastPresence(userID, false, nil)
	}
}

func (h *Hub) setSubscriptions(c *Client, devices []string, replace bool) {
	c.mu.Lock()
	if c.subscriptions == nil {
		c.subscriptions = make(map[string]struct{})
	}
	old := c.subscriptions
	next := make(map[string]struct{}, len(devices))
	if !replace {
		for k := range old {
			next[k] = struct{}{}
		}
	}
	for _, d := range devices {
		d = strings.TrimSpace(d)
		if d != "" {
			next[d] = struct{}{}
		}
	}
	c.subscriptions = next
	c.mu.Unlock()

	h.mu.Lock()
	if replace {
		for prev := range old {
			if _, still := next[prev]; !still {
				if set, ok := h.subscribers[prev]; ok {
					delete(set, c)
					if len(set) == 0 {
						delete(h.subscribers, prev)
					}
				}
			}
		}
	}
	for d := range next {
		set, ok := h.subscribers[d]
		if !ok {
			set = make(map[*Client]struct{})
			h.subscribers[d] = set
		}
		set[c] = struct{}{}
	}
	h.mu.Unlock()
}

func (h *Hub) removeSubscriptions(c *Client, devices []string) {
	c.mu.Lock()
	for _, d := range devices {
		delete(c.subscriptions, d)
	}
	c.mu.Unlock()

	h.mu.Lock()
	for _, d := range devices {
		if set, ok := h.subscribers[d]; ok {
			delete(set, c)
			if len(set) == 0 {
				delete(h.subscribers, d)
			}
		}
	}
	h.mu.Unlock()
}

// broadcastPresence notifies explicit subscribers AND same-account online devices.
func (h *Hub) broadcastPresence(deviceID string, online bool, src *Client) {
	platform, version := "", ""
	var acctUID int64
	if src != nil {
		_, _, platform, version, _, _, acctUID = src.identity()
	}
	if acctUID == 0 {
		if ad, err := h.store.GetAccountDeviceByDeviceID(deviceID); err == nil {
			acctUID = ad.UserID
			if platform == "" {
				platform = ad.Platform
			}
		}
	}
	lastSeen := time.Now().Unix()

	targets := make(map[*Client]struct{})
	h.mu.RLock()
	if subs, ok := h.subscribers[deviceID]; ok {
		for sub := range subs {
			if sub != src {
				targets[sub] = struct{}{}
			}
		}
	}
	if acctUID > 0 {
		for uid, cl := range h.clientsByID {
			if cl == src || !isHostIdentity(uid) {
				continue
			}
			_, _, _, _, _, _, cuid := cl.identity()
			if cuid == acctUID {
				targets[cl] = struct{}{}
			}
		}
	}
	h.mu.RUnlock()

	if len(targets) == 0 {
		return
	}
	msg := map[string]any{
		"type":      "presence_update",
		"id":        deviceID,
		"online":    online,
		"last_seen": lastSeen,
	}
	if platform != "" {
		msg["platform"] = platform
	}
	if version != "" {
		msg["version"] = version
	}
	payload, err := json.Marshal(msg)
	if err != nil {
		return
	}
	for t := range targets {
		_ = t.sendRaw(payload)
	}
}

// Read the committed binding while serialized with registration and other updates.
func (h *Hub) RefreshAccountBinding(publicKey string) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if c := h.clientsByPub[publicKey]; c != nil {
		h.refreshAccountBindingLocked(c, publicKey)
	}
}

func (h *Hub) refreshAccountBindingLocked(c *Client, publicKey string) {
	var userID int64
	if device, err := h.store.GetAccountDeviceByPublicKey(publicKey); err == nil {
		userID = device.UserID
	}
	c.mu.Lock()
	c.accountUserID = userID
	c.mu.Unlock()
}

func (h *Hub) NotifyDeviceUnbound(old store.AccountDevice, reason, reboundKey string) {
	h.RefreshAccountBinding(old.PublicKey)
	extra := old.PublicKey
	if extra == reboundKey {
		extra = ""
	}
	h.NotifyAccountEvent(old.UserID, map[string]any{
		"type": "account_device_revoked", "device_id": old.DeviceID,
		"public_key": old.PublicKey, "reason": reason,
	}, extra, reboundKey)
}

// NotifyAccountEvent broadcasts an account event (joined/updated/revoked) to all
// online devices belonging to userID (optionally adding extraPublicKey or skipping excludePublicKey).
func (h *Hub) NotifyAccountEvent(userID int64, payload map[string]any, extraPublicKey, excludePublicKey string) {
	data, err := json.Marshal(payload)
	if err != nil {
		return
	}
	targets := make(map[*Client]struct{})
	h.mu.RLock()
	for uid, cl := range h.clientsByID {
		if !isHostIdentity(uid) {
			continue
		}
		_, pk, _, _, _, _, cuid := cl.identity()
		if cuid == userID && (excludePublicKey == "" || pk != excludePublicKey) {
			targets[cl] = struct{}{}
		}
	}
	if extraPublicKey != "" {
		if cl, ok := h.clientsByPub[extraPublicKey]; ok {
			targets[cl] = struct{}{}
		}
	}
	h.mu.RUnlock()

	for t := range targets {
		if err := t.sendRaw(data); err != nil {
			// Reconnecting hosts fetch a fresh roster after a lost notification.
			_ = t.conn.Close()
		}
	}
}

// Stats returns live counts matching crossdesk-server's GET /stats JSON format.
func (h *Hub) Stats() StatsSnapshot {
	h.mu.RLock()
	defer h.mu.RUnlock()

	var snap StatsSnapshot
	snap.OnlineDurationSeconds = int64(time.Since(h.startedAt).Seconds())
	snap.ServerVersion = config.ServerVersion
	snap.SessionResumeVersion = 1

	for uid, cl := range h.clientsByID {
		_, _, platform, _, _, _, _ := cl.identity()
		if isHostIdentity(uid) {
			snap.OnlineDeviceCount++
		}
		p := strings.ToLower(platform)
		switch {
		case strings.HasPrefix(uid, "cli"):
			snap.OnlineCLIClientCount++
		case strings.Contains(uid, "web") || p == "web":
			snap.OnlineWebClientCount++
		case p == "android" || p == "ios" || p == "harmonyos":
			snap.OnlineMobileClientCount++
		default:
			if isHostIdentity(uid) {
				snap.OnlinePCClientCount++
			}
		}
	}

	for _, sess := range h.sessions {
		if sess.Recovering {
			snap.RecoveringConnectionCount++
		} else if sess.Alive {
			snap.ActiveConnectionCount++
		}
	}
	return snap
}

func isHostIdentity(id string) bool {
	if len(id) != 9 {
		return false
	}
	for i := range len(id) {
		if id[i] < '0' || id[i] > '9' {
			return false
		}
	}
	return true
}
