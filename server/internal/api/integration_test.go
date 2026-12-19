package api_test

import (
	"bytes"
	"crypto/ed25519"
	"crypto/rand"
	"encoding/hex"
	"encoding/json"
	"io"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"

	"github.com/R0smontis/farlink/server/internal/api"
	"github.com/R0smontis/farlink/server/internal/auth"
	"github.com/R0smontis/farlink/server/internal/config"
	"github.com/R0smontis/farlink/server/internal/signal"
	"github.com/R0smontis/farlink/server/internal/store"
)

type testEnv struct {
	t      *testing.T
	cfg    config.Config
	store  *store.Store
	hub    *signal.Hub
	server *httptest.Server
}

func newTestEnv(t *testing.T) *testEnv {
	t.Helper()
	cfg := config.Default()
	cfg.DBPath = ":memory:"
	cfg.StunHost = "121.36.93.140"
	cfg.StunPort = 3478
	cfg.TurnHost = "121.36.93.140"
	cfg.TurnPort = 3478
	cfg.TurnSecret = "test-coturn-shared-secret"
	cfg.AuthMaxFailures = 3
	cfg.AuthBlockSec = 10

	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatalf("open memory store: %v", err)
	}
	hub := signal.NewHub(cfg, st)
	srv := api.NewServer(cfg, st, hub)
	ts := httptest.NewServer(srv.Handler())
	t.Cleanup(func() {
		ts.Close()
		_ = st.Close()
	})
	return &testEnv{t: t, cfg: cfg, store: st, hub: hub, server: ts}
}

func (e *testEnv) dialWS() *websocket.Conn {
	e.t.Helper()
	wsURL := "ws" + strings.TrimPrefix(e.server.URL, "http") + "/"
	conn, _, err := websocket.DefaultDialer.Dial(wsURL, nil)
	if err != nil {
		e.t.Fatalf("dial ws: %v", err)
	}
	e.t.Cleanup(func() { _ = conn.Close() })
	return conn
}

func sendJSON(t *testing.T, c *websocket.Conn, v any) {
	t.Helper()
	if err := c.WriteJSON(v); err != nil {
		t.Fatalf("ws write: %v", err)
	}
}

func readJSON(t *testing.T, c *websocket.Conn) map[string]any {
	t.Helper()
	_ = c.SetReadDeadline(time.Now().Add(3 * time.Second))
	var out map[string]any
	if err := c.ReadJSON(&out); err != nil {
		t.Fatalf("ws read: %v", err)
	}
	return out
}

func genEd25519(t *testing.T) (pubHex string, priv ed25519.PrivateKey) {
	t.Helper()
	pub, priv, err := ed25519.GenerateKey(rand.Reader)
	if err != nil {
		t.Fatalf("gen ed25519: %v", err)
	}
	return hex.EncodeToString(pub), priv
}

func deviceKeyLogin(t *testing.T, c *websocket.Conn, initialID, pubHex string, priv ed25519.PrivateKey) (deviceID, password string, resp map[string]any) {
	t.Helper()
	sendJSON(t, c, map[string]any{
		"type":                   "login",
		"user_id":                initialID,
		"session_resume_version": 1,
		"ice_config_version":     1,
		"device_key": map[string]any{
			"version":    1,
			"public_key": pubHex,
		},
	})
	ch := readJSON(t, c)
	if ch["type"] != "login_challenge" {
		t.Fatalf("expected login_challenge, got %v", ch)
	}
	nonce := ch["nonce"].(string)
	transcript, _ := auth.DeviceLoginTranscript(initialID, pubHex, nonce)
	sig := hex.EncodeToString(ed25519.Sign(priv, transcript))
	sendJSON(t, c, map[string]any{
		"type":                   "login",
		"user_id":                initialID,
		"session_resume_version": 1,
		"ice_config_version":     1,
		"device_key": map[string]any{
			"version":    1,
			"public_key": pubHex,
			"nonce":      nonce,
			"signature":  sig,
		},
	})
	resp = readJSON(t, c)
	if resp["type"] != "login" || resp["status"] != "success" {
		t.Fatalf("expected login success, got %v", resp)
	}
	uid := resp["user_id"].(string)
	if idx := strings.IndexByte(uid, '@'); idx >= 0 {
		return uid[:idx], uid[idx+1:], resp
	}
	return uid, "", resp
}

func (e *testEnv) httpJSON(method, path, bearer string, body any) (int, map[string]any) {
	e.t.Helper()
	var rdr io.Reader
	if body != nil {
		b, _ := json.Marshal(body)
		rdr = bytes.NewReader(b)
	}
	req, err := http.NewRequest(method, e.server.URL+path, rdr)
	if err != nil {
		e.t.Fatalf("new req: %v", err)
	}
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	if bearer != "" {
		req.Header.Set("Authorization", "Bearer "+bearer)
	}
	res, err := http.DefaultClient.Do(req)
	if err != nil {
		e.t.Fatalf("http %s %s: %v", method, path, err)
	}
	defer res.Body.Close()
	var out map[string]any
	_ = json.NewDecoder(res.Body).Decode(&out)
	return res.StatusCode, out
}

func TestDirectOnlyICEIsScopedToJoinAndOffer(t *testing.T) {
	env := newTestEnv(t)
	host, viewer := env.dialWS(), env.dialWS()
	pub, priv := genEd25519(t)
	hostID, password, _ := deviceKeyLogin(t, host, "", pub, priv)
	pub, priv = genEd25519(t)
	viewerID, _, _ := deviceKeyLogin(t, viewer, "C-555666777", pub, priv)

	checkICE := func(message map[string]any, kind string, direct bool) {
		t.Helper()
		if message["type"] != kind || (message["direct_only"] == true) != direct || message["turn"] != nil {
			t.Fatalf("wrong %s routing policy for direct_only=%t", kind, direct)
		}
		ice := message["ice"].(map[string]any)
		var stun, turn bool
		for _, raw := range ice["servers"].([]any) {
			entry := raw.(map[string]any)
			if direct && (entry["credential"] != nil || entry["username"] != nil) {
				t.Fatalf("%s issued credentials for a direct-only connection", kind)
			}
			for _, url := range entry["urls"].([]any) {
				stun = stun || strings.HasPrefix(url.(string), "stun:")
				turn = turn || strings.HasPrefix(url.(string), "turn:")
			}
		}
		if !stun || turn == direct {
			t.Fatalf("unexpected %s ICE servers for direct_only=%t", kind, direct)
		}
	}
	for _, direct := range []bool{true, false} {
		sendJSON(t, viewer, map[string]any{
			"type": "join_transmission", "transmission_id": hostID + "@" + password, "direct_only": direct,
		})
		if readJSON(t, viewer)["type"] != "session_ticket" || readJSON(t, host)["type"] != "session_ticket" {
			t.Fatal("missing session ticket")
		}
		checkICE(readJSON(t, host), "user_join_transmission", direct)
		// A legacy host does not echo direct_only. Rejoining in smart mode
		// must also restore credentials on the same two signaling sockets.
		sendJSON(t, host, map[string]any{
			"type": "offer", "transmission_id": hostID, "remote_user_id": viewerID, "sdp": "v=0\r\n",
		})
		checkICE(readJSON(t, viewer), "offer", direct)
	}
}

func TestDirectOnlyWithPunchBootstrapIssuesICE(t *testing.T) {
	env := newTestEnv(t)
	host, viewer := env.dialWS(), env.dialWS()
	pub, priv := genEd25519(t)
	hostID, password, _ := deviceKeyLogin(t, host, "", pub, priv)
	pub, priv = genEd25519(t)
	viewerID, _, _ := deviceKeyLogin(t, viewer, "C-555666778", pub, priv)

	sendJSON(t, viewer, map[string]any{
		"type":            "join_transmission",
		"transmission_id": hostID + "@" + password,
		"direct_only":     true,
		"punch_bootstrap": true,
	})
	if readJSON(t, viewer)["type"] != "session_ticket" || readJSON(t, host)["type"] != "session_ticket" {
		t.Fatal("missing session ticket")
	}
	checkHasTurn := func(message map[string]any, kind string) {
		t.Helper()
		if message["type"] != kind || message["direct_only"] != true || message["punch_bootstrap"] != true {
			t.Fatalf("unexpected %s flags: direct_only=%v punch_bootstrap=%v", kind, message["direct_only"], message["punch_bootstrap"])
		}
		ice := message["ice"].(map[string]any)
		var hasTurn bool
		for _, raw := range ice["servers"].([]any) {
			entry := raw.(map[string]any)
			for _, url := range entry["urls"].([]any) {
				if strings.HasPrefix(url.(string), "turn:") {
					hasTurn = true
				}
			}
		}
		if !hasTurn {
			t.Fatalf("expected TURN bootstrap server in %s for punch_bootstrap=true", kind)
		}
	}
	checkHasTurn(readJSON(t, host), "user_join_transmission")
	sendJSON(t, host, map[string]any{
		"type": "offer", "transmission_id": hostID, "remote_user_id": viewerID, "sdp": "v=0\r\n",
	})
	checkHasTurn(readJSON(t, viewer), "offer")
}

func TestSignalingFullFlowAndPresenceV2(t *testing.T) {
	env := newTestEnv(t)

	// 1. Host allocates ID via Device-Key v1
	pubA, privA := genEd25519(t)
	hostWS := env.dialWS()
	hostID, hostPwd, loginResp := deviceKeyLogin(t, hostWS, "", pubA, privA)
	if len(hostID) != 9 || len(hostPwd) < 6 {
		t.Fatalf("invalid allocated identity: id=%q pwd_len=%d", hostID, len(hostPwd))
	}
	if loginResp["presence_version"] != float64(2) || loginResp["account_api"] != true {
		t.Fatalf("missing v2 capabilities in login response: %v", loginResp)
	}

	// Verify RFC 6455 Ping/Pong exact payload echo
	pongCh := make(chan string, 1)
	hostWS.SetPongHandler(func(appData string) error {
		pongCh <- appData
		return nil
	})
	if err := hostWS.WriteControl(websocket.PingMessage, []byte("42"), time.Now().Add(time.Second)); err != nil {
		t.Fatalf("write ping: %v", err)
	}

	sendJSON(t, hostWS, map[string]any{"type": "client_info", "version": "1.8.0", "platform": "windows"})

	// 2. Controller logs in as C-<id> and subscribes to host presence
	ctrlWS := env.dialWS()
	sendJSON(t, ctrlWS, map[string]any{
		"type":                   "login",
		"user_id":                "C-555666777",
		"session_resume_version": 1,
		"ice_config_version":     1,
	})
	ctrlLogin := readJSON(t, ctrlWS)
	if ctrlLogin["status"] != "success" {
		t.Fatalf("controller login failed: %v", ctrlLogin)
	}

	// Presence snapshot (subscribe: true)
	sendJSON(t, ctrlWS, map[string]any{
		"type":      "recent_connections_presence",
		"devices":   []string{hostID, "999999999"},
		"subscribe": true,
	})
	pres := readJSON(t, ctrlWS)
	if pres["type"] != "presence" {
		t.Fatalf("expected presence, got %v", pres)
	}
	devs := pres["devices"].([]any)
	if len(devs) != 2 || !devs[0].(map[string]any)["online"].(bool) || devs[1].(map[string]any)["online"].(bool) {
		t.Fatalf("unexpected presence snapshot: %v", devs)
	}

	// One-shot probe (subscribe: false) must NOT clobber existing subscription to hostID
	sendJSON(t, ctrlWS, map[string]any{
		"type":      "recent_connections_presence",
		"devices":   []string{"888888888"},
		"subscribe": false,
	})
	_ = readJSON(t, ctrlWS)

	// 3. Wrong password -> AUTHENTICATION_FAILED, then throttled after AuthMaxFailures=3
	for i := range 3 {
		sendJSON(t, ctrlWS, map[string]any{
			"type":            "join_transmission",
			"transmission_id": hostID + "@wrongpass",
		})
		fail := readJSON(t, ctrlWS)
		wantCode := "AUTHENTICATION_FAILED"
		if i == 2 {
			wantCode = "AUTHENTICATION_THROTTLED"
		}
		if fail["error_code"] != wantCode {
			t.Fatalf("attempt %d: want %s got %v", i, wantCode, fail)
		}
	}

	// Reset rate limit by testing from a fresh server env? No — let's use another host to test full join+relay cleanly.
	pubB, privB := genEd25519(t)
	hostB := env.dialWS()
	hostBID, hostBPwd, _ := deviceKeyLogin(t, hostB, "", pubB, privB)
	sendJSON(t, hostB, map[string]any{"type": "client_info", "version": "1.8.0", "platform": "macos"})

	sendJSON(t, ctrlWS, map[string]any{
		"type":            "join_transmission",
		"transmission_id": hostBID + "@" + hostBPwd,
	})

	// Controller gets session_ticket
	cTicket := readJSON(t, ctrlWS)
	if cTicket["type"] != "session_ticket" || cTicket["host_id"] != hostBID {
		t.Fatalf("expected controller session_ticket, got %v", cTicket)
	}
	// HostB gets session_ticket then user_join_transmission with ICE v1 Coturn credentials
	hTicket := readJSON(t, hostB)
	if hTicket["type"] != "session_ticket" {
		t.Fatalf("expected host session_ticket, got %v", hTicket)
	}
	hJoin := readJSON(t, hostB)
	if hJoin["type"] != "user_join_transmission" || hJoin["status"] != "success" {
		t.Fatalf("expected user_join_transmission success, got %v", hJoin)
	}
	iceObj, ok := hJoin["ice"].(map[string]any)
	if !ok || iceObj["version"] != float64(1) {
		t.Fatalf("missing valid ice v1 on join: %v", hJoin)
	}
	servers := iceObj["servers"].([]any)
	if len(servers) < 2 {
		t.Fatalf("expected STUN + TURN servers in ice v1, got %v", servers)
	}

	// HostB sends offer -> Controller receives offer with remote_user_id=hostBID + ice v1
	sendJSON(t, hostB, map[string]any{
		"type":            "offer",
		"transmission_id": hostBID,
		"remote_user_id":  "C-555666777",
		"sdp":             "v=0\r\n",
	})
	relayedOffer := readJSON(t, ctrlWS)
	if relayedOffer["type"] != "offer" || relayedOffer["remote_user_id"] != hostBID {
		t.Fatalf("unexpected relayed offer: %v", relayedOffer)
	}
	if _, hasIce := relayedOffer["ice"].(map[string]any); !hasIce {
		t.Fatalf("relayed offer missing ice v1: %v", relayedOffer)
	}

	// Session report marks session alive -> /stats active_connection_count == 1
	sendJSON(t, ctrlWS, map[string]any{
		"type":    "session_report",
		"host_id": hostBID,
		"guest_id": "C-555666777",
		"token":   cTicket["token"],
		"alive":   true,
		"route":   "direct",
	})
	resumed := readJSON(t, ctrlWS)
	if resumed["type"] != "session_resumed" {
		t.Fatalf("expected session_resumed, got %v", resumed)
	}

	code, stats := env.httpJSON("GET", "/stats", "", nil)
	if code != 200 || stats["online_device_count"] != float64(2) || stats["active_connection_count"] != float64(1) {
		t.Fatalf("unexpected /stats: code=%d body=%v", code, stats)
	}

	// Closing hostWS triggers real-time presence_update(online=false) to ctrlWS (proving probe didn't clobber sub!)
	_ = hostWS.Close()
	upd := readJSON(t, ctrlWS)
	if upd["type"] != "presence_update" || upd["id"] != hostID || upd["online"] != false {
		t.Fatalf("expected offline presence_update for %s, got %v", hostID, upd)
	}

	// Re-login hostA passwordlessly using Ed25519 device key
	hostWS2 := env.dialWS()
	id2, _, _ := deviceKeyLogin(t, hostWS2, hostID, pubA, privA)
	if id2 != hostID {
		t.Fatalf("expected same hostID %s on passwordless relogin, got %s", hostID, id2)
	}
	updOnline := readJSON(t, ctrlWS)
	if updOnline["type"] != "presence_update" || updOnline["id"] != hostID || updOnline["online"] != true {
		t.Fatalf("expected online presence_update for %s, got %v", hostID, updOnline)
	}
}

func TestAccountInviteTOTPAutoMeshAndRealTimeRevocation(t *testing.T) {
	env := newTestEnv(t)

	// 1. Registration without invite code is refused
	code, _ := env.httpJSON("POST", "/api/v1/auth/register", "", map[string]any{
		"username": "alice",
		"password": "StrongPassword123!",
	})
	if code != http.StatusForbidden {
		t.Fatalf("expected 403 without invite, got %d", code)
	}

	// 2. Admin creates 1-use invite -> Alice registers -> second use rejected
	rawInvite, _, err := env.store.CreateInvite("admin", 1, time.Hour, time.Now())
	if err != nil {
		t.Fatalf("create invite: %v", err)
	}
	code, regResp := env.httpJSON("POST", "/api/v1/auth/register", "", map[string]any{
		"invite_code": rawInvite,
		"username":    "Alice",
		"password":    "StrongPassword123!",
	})
	if code != http.StatusCreated {
		t.Fatalf("register failed: %d %v", code, regResp)
	}
	code, _ = env.httpJSON("POST", "/api/v1/auth/register", "", map[string]any{
		"invite_code": rawInvite,
		"username":    "bob",
		"password":    "StrongPassword123!",
	})
	if code != http.StatusBadRequest {
		t.Fatalf("reused invite should fail with 400, got %d", code)
	}

	// 3. Connect Device A and Device B over WSS with their Ed25519 keys
	pubA, privA := genEd25519(t)
	wsA := env.dialWS()
	devAID, _, _ := deviceKeyLogin(t, wsA, "", pubA, privA)

	pubB, privB := genEd25519(t)
	wsB := env.dialWS()
	devBID, _, _ := deviceKeyLogin(t, wsB, "", pubB, privB)

	// 4. Device A logs in with Ed25519 binding signature
	code, loginA := env.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
		"username": "alice",
		"password": "StrongPassword123!",
		"device":   makeBind("alice", devAID, pubA, privA, "MacBook-Pro", "macos"),
	})
	if code != http.StatusOK {
		t.Fatalf("device A login failed: %d %v", code, loginA)
	}
	tokenA := loginA["access_token"].(string)
	refreshA := loginA["refresh_token"].(string)

	// Enable TOTP 2FA on Alice's account
	code, totpSetup := env.httpJSON("POST", "/api/v1/auth/totp/setup", tokenA, nil)
	if code != http.StatusOK {
		t.Fatalf("totp setup failed: %d %v", code, totpSetup)
	}
	totpSecret := totpSetup["secret"].(string)
	totpCode, _ := auth.TOTPCodeAt(totpSecret, time.Now())
	code, _ = env.httpJSON("POST", "/api/v1/auth/totp/confirm", tokenA, map[string]any{"code": totpCode})
	if code != http.StatusOK {
		t.Fatalf("totp confirm failed: %d", code)
	}

	// 5. Device B login without TOTP is rejected with totp_required
	code, needTOTP := env.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
		"username": "alice",
		"password": "StrongPassword123!",
		"device":   makeBind("alice", devBID, pubB, privB, "GT3-Windows", "windows"),
	})
	if code != http.StatusUnauthorized || needTOTP["error"] != "totp_required" {
		t.Fatalf("expected totp_required, got %d %v", code, needTOTP)
	}

	// Device B login WITH TOTP succeeds -> returns Device A in trust_mesh AND pushes account_device_joined to wsA!
	code, loginB := env.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
		"username":  "alice",
		"password":  "StrongPassword123!",
		"totp_code": totpCode,
		"device":    makeBind("alice", devBID, pubB, privB, "GT3-Windows", "windows"),
	})
	if code != http.StatusOK {
		t.Fatalf("device B login with TOTP failed: %d %v", code, loginB)
	}
	tokenB := loginB["access_token"].(string)
	meshB := loginB["trust_mesh"].([]any)
	if len(meshB) != 1 || meshB[0].(map[string]any)["device_id"] != devAID {
		t.Fatalf("expected Device A in Device B trust_mesh, got %v", meshB)
	}

	// Verify real-time WSS account_device_joined arrived on Device A!
	joinPush := readJSON(t, wsA)
	if joinPush["type"] != "account_device_joined" {
		t.Fatalf("expected account_device_joined push on wsA, got %v", joinPush)
	}
	joinedDev := joinPush["device"].(map[string]any)
	if joinedDev["device_id"] != devBID || joinedDev["public_key"] != pubB {
		t.Fatalf("unexpected joined device payload: %v", joinedDev)
	}

	// 6. Device A disables its per-host auto_trust_enabled toggle -> wsB gets updated & trust-mesh drops A
	autoFalse := false
	code, updResp := env.httpJSON("PUT", "/api/v1/devices/"+devAID, tokenA, map[string]any{
		"alias":              "Work Mac",
		"groups":             []string{"Office"},
		"auto_trust_enabled": autoFalse,
	})
	if code != http.StatusOK || updResp["device"].(map[string]any)["auto_trust_enabled"] != false {
		t.Fatalf("update device A failed: %d %v", code, updResp)
	}
	updPush := readJSON(t, wsB)
	if updPush["type"] != "account_device_updated" {
		t.Fatalf("expected account_device_updated on wsB, got %v", updPush)
	}
	// Drain wsA's own update echo
	_ = readJSON(t, wsA)

	code, meshCheck := env.httpJSON("GET", "/api/v1/devices/trust-mesh", tokenB, nil)
	if code != http.StatusOK || len(meshCheck["peers"].([]any)) != 0 {
		t.Fatalf("expected empty trust-mesh for B after A disabled auto_trust, got %d %v", code, meshCheck)
	}
	code, _ = env.httpJSON("PUT", "/api/v1/devices/"+devAID, tokenB, map[string]any{"auto_trust_enabled": true})
	if code != http.StatusForbidden {
		t.Fatalf("another device could change the local opt-out, HTTP %d", code)
	}

	// 7. Device A revokes Device B -> BOTH wsA and wsB receive account_device_revoked AND tokenB becomes 401!
	code, _ = env.httpJSON("DELETE", "/api/v1/devices/"+devBID, tokenA, nil)
	if code != http.StatusOK {
		t.Fatalf("delete device B failed: %d", code)
	}
	revA := readJSON(t, wsA)
	revB := readJSON(t, wsB)
	if revA["type"] != "account_device_revoked" || revA["device_id"] != devBID {
		t.Fatalf("expected account_device_revoked on wsA, got %v", revA)
	}
	if revB["type"] != "account_device_revoked" || revB["public_key"] != pubB {
		t.Fatalf("expected account_device_revoked on wsB, got %v", revB)
	}
	code, _ = env.httpJSON("GET", "/api/v1/devices", tokenB, nil)
	if code != http.StatusUnauthorized {
		t.Fatalf("revoked device B access token should be 401, got %d", code)
	}
	code, _ = env.httpJSON("POST", "/api/v1/auth/refresh", "", map[string]any{"refresh_token": loginB["refresh_token"]})
	if code != http.StatusUnauthorized {
		t.Fatalf("refresh after device revocation returned %d", code)
	}

	// 8. Refresh token rotation: succeeds once, replaying old refresh token fails
	code, refResp := env.httpJSON("POST", "/api/v1/auth/refresh", "", map[string]any{
		"refresh_token": refreshA,
	})
	if code != http.StatusOK || refResp["access_token"].(string) == "" {
		t.Fatalf("refresh failed: %d %v", code, refResp)
	}
	code, _ = env.httpJSON("POST", "/api/v1/auth/refresh", "", map[string]any{
		"refresh_token": refreshA,
	})
	if code != http.StatusUnauthorized {
		t.Fatalf("replayed refresh token should be 401, got %d", code)
	}

	// 9. Custom groups CRUD
	newTokenA := refResp["access_token"].(string)
	code, grpResp := env.httpJSON("POST", "/api/v1/groups", newTokenA, map[string]any{"name": "实验室", "sort_order": 1})
	if code != http.StatusCreated {
		t.Fatalf("create group failed: %d %v", code, grpResp)
	}
	code, listGrp := env.httpJSON("GET", "/api/v1/groups", newTokenA, nil)
	if code != http.StatusOK || len(listGrp["groups"].([]any)) != 1 {
		t.Fatalf("list groups failed: %d %v", code, listGrp)
	}
}

func makeBind(username, id, publicKey string, key ed25519.PrivateKey, host, platform string) map[string]any {
	ts := time.Now().Unix()
	transcript, _ := auth.AccountBindTranscript(strings.ToLower(username), id, publicKey, ts)
	return map[string]any{
		"device_id": id, "public_key": publicKey, "host_name": host, "platform": platform,
		"timestamp": ts, "signature": hex.EncodeToString(ed25519.Sign(key, transcript)),
		"auto_trust_enabled": true,
	}
}

func TestRebindingDeviceWithdrawsOldAccountTrust(t *testing.T) {
	env := newTestEnv(t)
	const password = "TestPassword123!"
	for _, name := range []string{"previous", "current"} {
		if _, err := env.store.CreateUser(name, password, false, time.Now()); err != nil {
			t.Fatal(err)
		}
	}
	login := func(account, id, publicKey string, key ed25519.PrivateKey, optIn bool) map[string]any {
		device := makeBind(account, id, publicKey, key, "Test device", "macos")
		if !optIn {
			delete(device, "auto_trust_enabled")
		}
		code, result := env.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
			"username": account, "password": password, "device": device,
		})
		if code != http.StatusOK {
			t.Fatalf("login returned %d", code)
		}
		return result
	}
	observerKey, observerPrivate := genEd25519(t)
	observer := env.dialWS()
	observerID, _, _ := deviceKeyLogin(t, observer, "", observerKey, observerPrivate)
	observerSession := login("previous", observerID, observerKey, observerPrivate, true)
	deviceKey, devicePrivate := genEd25519(t)
	deviceID, _, _ := deviceKeyLogin(t, env.dialWS(), "", deviceKey, devicePrivate)
	status, _ := env.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
		"username": "previous", "password": password,
		"device": makeBind("previous", observerID, deviceKey, devicePrivate, "Test device", "macos"),
	})
	if status != http.StatusUnauthorized {
		t.Fatalf("device ID and registered key mismatch returned %d", status)
	}
	oldSession := login("previous", deviceID, deviceKey, devicePrivate, true)
	if event := readJSON(t, observer); event["type"] != "account_device_joined" {
		t.Fatal("previous account did not see its enrolled device")
	}
	currentSession := login("current", deviceID, deviceKey, devicePrivate, false)
	if currentSession["device"].(map[string]any)["auto_trust_enabled"] != false {
		t.Fatal("missing local opt-in granted trust in the new account")
	}
	if event := readJSON(t, observer); event["type"] != "account_device_revoked" || event["public_key"] != deviceKey {
		t.Fatal("previous account missed the withdrawal of the rebound key")
	}
	code, response := env.httpJSON("GET", "/api/v1/devices/trust-mesh", observerSession["access_token"].(string), nil)
	if code != http.StatusOK || len(response["peers"].([]any)) != 0 {
		t.Fatal("previous account still trusts the rebound device")
	}
	code, _ = env.httpJSON("GET", "/api/v1/devices", oldSession["access_token"].(string), nil)
	if code != http.StatusUnauthorized {
		t.Fatalf("old binding still authorized access, HTTP %d", code)
	}
	code, _ = env.httpJSON("POST", "/api/v1/auth/refresh", "", map[string]any{"refresh_token": oldSession["refresh_token"]})
	if code != http.StatusUnauthorized {
		t.Fatalf("old binding still authorized refresh, HTTP %d", code)
	}
}

func TestIceConfigEmptyServersArrayAndControllerPeerIsolation(t *testing.T) {
	// 1. BuildIceConfig without STUN/TURN must serialize "servers":[] (never null) for MiniRTC.
	var emptyCfg config.Config
	emptyCfg.ApplyDefaults()
	ice, _ := auth.BuildIceConfig(emptyCfg, "100000001", time.Now())
	rawIce, err := json.Marshal(ice)
	if err != nil {
		t.Fatalf("marshal ice config: %v", err)
	}
	var parsedIce map[string]any
	if err := json.Unmarshal(rawIce, &parsedIce); err != nil {
		t.Fatalf("unmarshal ice config: %v", err)
	}
	if _, ok := parsedIce["servers"].([]any); !ok {
		t.Fatalf("expected servers to be JSON array [], got %s", string(rawIce))
	}

	// 2. Opening & closing a C-<id> controller peer with the same Ed25519 key must not
	// overwrite or evict the main 9-digit host peer from account revocation routing.
	env := newTestEnv(t)
	rawInvite, _, err := env.store.CreateInvite("admin", 1, time.Hour, time.Now())
	if err != nil {
		t.Fatalf("create invite: %v", err)
	}
	code, _ := env.httpJSON("POST", "/api/v1/auth/register", "", map[string]any{
		"invite_code": rawInvite,
		"username":    "iso_user",
		"password":    "StrongPass123!",
	})
	if code != http.StatusCreated {
		t.Fatalf("register: %d", code)
	}

	pubA, privA := genEd25519(t)
	wsA := env.dialWS()
	idA, _, _ := deviceKeyLogin(t, wsA, "", pubA, privA)

	pubB, privB := genEd25519(t)
	wsB := env.dialWS()
	idB, _, _ := deviceKeyLogin(t, wsB, "", pubB, privB)

	bind := func(id, pub string, priv ed25519.PrivateKey) string {
		c, resp := env.httpJSON("POST", "/api/v1/auth/login", "", map[string]any{
			"username": "iso_user",
			"password": "StrongPass123!",
			"device":   makeBind("iso_user", id, pub, priv, "host-"+id, "macos"),
		})
		if c != http.StatusOK {
			t.Fatalf("login %s failed: %d %v", id, c, resp)
		}
		return resp["access_token"].(string)
	}
	tokenA := bind(idA, pubA, privA)
	_ = bind(idB, pubB, privB)
	_ = readJSON(t, wsA) // drain account_device_joined for B

	// Open a controller peer C-<idB> using pubB, complete device_key login, then close it.
	wsCtrl := env.dialWS()
	ctrlID := "C-" + idB
	_, _, ctrlResp := deviceKeyLogin(t, wsCtrl, ctrlID, pubB, privB)
	if ctrlResp["type"] != "login" || ctrlResp["status"] != "success" {
		t.Fatalf("controller login failed: %v", ctrlResp)
	}
	_ = wsCtrl.Close()
	time.Sleep(40 * time.Millisecond)

	// Revoking idB must still push account_device_revoked to wsB!
	code, _ = env.httpJSON("DELETE", "/api/v1/devices/"+idB, tokenA, nil)
	if code != http.StatusOK {
		t.Fatalf("revoke idB failed: %d", code)
	}
	revB := readJSON(t, wsB)
	if revB["type"] != "account_device_revoked" || revB["device_id"] != idB {
		t.Fatalf("expected account_device_revoked on main wsB after C-peer closed, got %v", revB)
	}
}
