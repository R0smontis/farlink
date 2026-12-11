package api_test

import (
	"crypto/tls"
	"crypto/x509"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"

	"github.com/R0smontis/farlink/server/internal/api"
	"github.com/R0smontis/farlink/server/internal/config"
	"github.com/R0smontis/farlink/server/internal/signal"
	"github.com/R0smontis/farlink/server/internal/store"
)

func TestActiveHostReconnectResumesAndExplicitLeaveCleansUp(t *testing.T) {
	cfg := config.Default()
	cfg.DBPath = ":memory:"
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatalf("open in-memory store: %v", err)
	}
	t.Cleanup(func() { _ = st.Close() })
	hub := signal.NewHub(cfg, st)
	server := httptest.NewTLSServer(api.NewServer(cfg, st, hub).Handler())
	t.Cleanup(server.Close)
	statsClient := server.Client()
	statsClient.Timeout = 3 * time.Second
	certs := x509.NewCertPool()
	certs.AddCert(server.Certificate())
	dialer := websocket.Dialer{
		HandshakeTimeout: 3 * time.Second,
		TLSClientConfig:  &tls.Config{RootCAs: certs, MinVersion: tls.VersionTLS12},
	}
	dial := func() *websocket.Conn {
		t.Helper()
		ws, _, err := dialer.Dial("wss"+strings.TrimPrefix(server.URL, "https")+"/", nil)
		if err != nil {
			t.Fatalf("dial trusted loopback WSS: %v", err)
		}
		t.Cleanup(func() { _ = ws.Close() })
		return ws
	}
	assertStats := func(online, active, recovering int) {
		t.Helper()
		res, err := statsClient.Get(server.URL + "/stats")
		if err != nil {
			t.Fatalf("GET /stats: %v", err)
		}
		defer res.Body.Close()
		var stats signal.StatsSnapshot
		if err := json.NewDecoder(res.Body).Decode(&stats); err != nil {
			t.Fatalf("decode /stats JSON: %v", err)
		}
		if res.StatusCode != http.StatusOK || stats.SessionResumeVersion != 1 ||
			stats.OnlineDeviceCount != online || stats.ActiveConnectionCount != active ||
			stats.RecoveringConnectionCount != recovering {
			t.Fatalf("unexpected /stats: HTTP=%d online=%d active=%d recovering=%d, want %d/%d/%d",
				res.StatusCode, stats.OnlineDeviceCount, stats.ActiveConnectionCount,
				stats.RecoveringConnectionCount, online, active, recovering)
		}
	}

	host := dial()
	hostPub, hostPriv := genEd25519(t)
	hostID, password, _ := deviceKeyLogin(t, host, "", hostPub, hostPriv)
	guest := dial()
	guestPub, guestPriv := genEd25519(t)
	guestID, _, _ := deviceKeyLogin(t, guest, "C-222333444", guestPub, guestPriv)

	sendJSON(t, guest, map[string]any{
		"type": "recent_connections_presence", "devices": []string{hostID}, "subscribe": true,
	})
	if got := readJSON(t, guest); got["type"] != "presence" {
		t.Fatal("controller did not receive a presence subscription snapshot")
	}
	sendJSON(t, guest, map[string]any{"type": "join_transmission", "transmission_id": hostID + "@" + password})
	gt, ht := readJSON(t, guest), readJSON(t, host)
	ticket, _ := gt["token"].(string)
	if gt["type"] != "session_ticket" || ht["type"] != "session_ticket" || ticket == "" ||
		ticket != ht["token"] || gt["host_id"] != hostID || ht["guest_id"] != guestID {
		t.Fatal("authorized pair did not receive matching session tickets")
	}
	join := readJSON(t, host)
	if join["type"] != "user_join_transmission" || join["status"] != "success" {
		t.Fatal("host did not receive successful join notice")
	}

	report := func(ws *websocket.Conn) {
		t.Helper()
		sendJSON(t, ws, map[string]any{
			"type": "session_report", "host_id": hostID, "guest_id": guestID,
			"token": ticket, "alive": true, "route": "direct",
		})
		if got := readJSON(t, ws); got["type"] != "session_resumed" {
			t.Fatal("existing session report ACK changed")
		}
	}
	report(guest)
	assertStats(1, 1, 0)

	// The host's transport closes mid-session. Presence must reflect the
	// offline host without counting the still-recoverable session as active.
	if err := host.Close(); err != nil {
		t.Fatalf("close host transport: %v", err)
	}
	expectPresence := func(online bool) {
		t.Helper()
		got := readJSON(t, guest)
		if got["type"] != "presence_update" || got["id"] != hostID || got["online"] != online {
			t.Fatalf("subscribed controller did not see host presence online=%t", online)
		}
	}
	expectPresence(false)
	assertStats(0, 0, 1)

	host = dial()
	id, _, _ := deviceKeyLogin(t, host, hostID, hostPub, hostPriv)
	if id != hostID {
		t.Fatal("reconnected host changed identity")
	}
	expectPresence(true)
	assertStats(1, 0, 1) // Presence alone must not mark the session resumed.
	report(host)
	report(guest) // Duplicate peer reports retain one active ticket.
	assertStats(1, 1, 0)

	// Replace the session on the same live sockets to exercise a delayed UI command.
	sendJSON(t, guest, map[string]any{"type": "join_transmission", "transmission_id": hostID + "@" + password})
	newGuest, newHost := readJSON(t, guest), readJSON(t, host)
	replacement := readJSON(t, host)
	newTicket, _ := newGuest["token"].(string)
	if newTicket == "" || newTicket == ticket || newHost["token"] != newTicket ||
		replacement["route_generation"] == join["route_generation"] {
		t.Fatal("replacement did not receive a distinct ticket and route generation")
	}
	ticket = newTicket
	sendJSON(t, host, map[string]any{"type": "disconnect_session", "remote_user_id": guestID, "route_generation": join["route_generation"]})
	report(host)
	// A valid report on the guest socket also checks that no stale close was delivered.
	report(guest)
	assertStats(1, 1, 0)
	sendJSON(t, host, map[string]any{"type": "disconnect_peer", "remote_user_id": guestID})
	if got := readJSON(t, guest); got["type"] != "user_leave_transmission" || got["user_id"] != hostID {
		t.Fatal("explicit disconnect did not notify the controller")
	}
	assertStats(1, 0, 0)

	// A controller that does not advertise the newer resume feature still
	// receives its first offer without an extra ticket frame in front of it.
	legacy := dial()
	const legacyID = "C-222333445"
	sendJSON(t, legacy, map[string]any{"type": "login", "user_id": legacyID})
	if got := readJSON(t, legacy); got["type"] != "login" || got["status"] != "success" {
		t.Fatal("legacy controller login failed")
	}
	sendJSON(t, legacy, map[string]any{"type": "join_transmission", "transmission_id": hostID + "@" + password})
	if got := readJSON(t, host); got["type"] != "session_ticket" || got["guest_id"] != legacyID || got["token"] == ticket {
		t.Fatal("versioned host did not receive a fresh ticket for the legacy peer")
	}
	legacyJoin := readJSON(t, host)
	if legacyJoin["type"] != "user_join_transmission" || legacyJoin["status"] != "success" {
		t.Fatal("versioned host did not receive the legacy join notice")
	}
	sendJSON(t, host, map[string]any{
		"type": "offer", "transmission_id": hostID, "remote_user_id": legacyID, "sdp": "v=0\r\n",
	})
	if got := readJSON(t, legacy); got["type"] != "offer" || got["remote_user_id"] != hostID {
		t.Fatal("legacy controller did not receive the offer as its first join frame")
	}
	sendJSON(t, host, map[string]any{"type": "disconnect_session", "remote_user_id": legacyID,
		"route_generation": legacyJoin["route_generation"]})
	if got := readJSON(t, legacy); got["type"] != "session_disconnected" ||
		got["route_generation"] != legacyJoin["route_generation"] || got["user_id"] != hostID {
		t.Fatal("disconnect did not identify the selected session")
	}
	if err := legacy.Close(); err != nil {
		t.Fatalf("close legacy controller: %v", err)
	}
	assertStats(1, 0, 0)
	if err := host.Close(); err != nil {
		t.Fatalf("close final host connection: %v", err)
	}
	expectPresence(false)
	assertStats(0, 0, 0)
}

func TestPasswordlessTrustedJoinGating(t *testing.T) {
	cfg := config.Default()
	cfg.DBPath = ":memory:"
	st, err := store.Open(cfg.DBPath)
	if err != nil {
		t.Fatalf("open in-memory store: %v", err)
	}
	t.Cleanup(func() { _ = st.Close() })
	hub := signal.NewHub(cfg, st)
	server := httptest.NewTLSServer(api.NewServer(cfg, st, hub).Handler())
	t.Cleanup(server.Close)
	certs := x509.NewCertPool()
	certs.AddCert(server.Certificate())
	dialer := websocket.Dialer{
		HandshakeTimeout: 3 * time.Second,
		TLSClientConfig:  &tls.Config{RootCAs: certs, MinVersion: tls.VersionTLS12},
	}
	dial := func() *websocket.Conn {
		t.Helper()
		ws, _, err := dialer.Dial("wss"+strings.TrimPrefix(server.URL, "https")+"/", nil)
		if err != nil {
			t.Fatalf("dial trusted loopback WSS: %v", err)
		}
		t.Cleanup(func() { _ = ws.Close() })
		return ws
	}

	host := dial()
	hostPub, hostPriv := genEd25519(t)
	hostID, _, _ := deviceKeyLogin(t, host, "", hostPub, hostPriv)

	keyGuest := dial()
	guestPub, guestPriv := genEd25519(t)
	guestID, _, _ := deviceKeyLogin(t, keyGuest, "C-333444555", guestPub, guestPriv)

	// 1. Legacy host (no trust_auth_version) rejects passwordless join.
	sendJSON(t, keyGuest, map[string]any{"type": "join_transmission", "transmission_id": hostID + "@"})
	if got := readJSON(t, keyGuest); got["type"] != "user_join_transmission" ||
		got["status"] != "failed" || got["error_code"] != "PASSWORD_REQUIRED" {
		t.Fatalf("expected PASSWORD_REQUIRED for legacy host, got %v", got)
	}

	// 2. Capable host advertises trust_auth_version=1.
	sendJSON(t, host, map[string]any{
		"type": "client_info", "platform": "macos", "version": "1.8.0", "trust_auth_version": 1,
	})
	// Wait briefly for hub to process client_info by doing a harmless ping/presence.
	sendJSON(t, keyGuest, map[string]any{"type": "recent_connections_presence", "devices": []string{hostID}})
	_ = readJSON(t, keyGuest)

	// 3. Unauthenticated legacy controller (no publicKey) still rejected without password.
	noKeyGuest := dial()
	sendJSON(t, noKeyGuest, map[string]any{"type": "login", "user_id": "C-444555666"})
	if got := readJSON(t, noKeyGuest); got["status"] != "success" {
		t.Fatal("legacy guest login failed")
	}
	sendJSON(t, noKeyGuest, map[string]any{"type": "join_transmission", "transmission_id": hostID + "@"})
	if got := readJSON(t, noKeyGuest); got["type"] != "user_join_transmission" ||
		got["status"] != "failed" || got["error_code"] != "PASSWORD_REQUIRED" {
		t.Fatalf("expected PASSWORD_REQUIRED for unauthenticated controller, got %v", got)
	}

	// 4. Device-key controller + trust-capable host succeeds without password and notifies host.
	sendJSON(t, keyGuest, map[string]any{"type": "join_transmission", "transmission_id": hostID + "@"})
	gt := readJSON(t, keyGuest)
	ht := readJSON(t, host)
	if gt["type"] != "session_ticket" || ht["type"] != "session_ticket" {
		t.Fatalf("expected session_ticket frames, got guest=%v host=%v", gt, ht)
	}
	trustReq := readJSON(t, host)
	if trustReq["type"] != "trust_auth_required" || trustReq["user_id"] != guestID {
		t.Fatalf("expected trust_auth_required for guest=%s, got %v", guestID, trustReq)
	}
	joinNotice := readJSON(t, host)
	if joinNotice["type"] != "user_join_transmission" || joinNotice["status"] != "success" ||
		joinNotice["trust_auth_required"] != true {
		t.Fatalf("expected joinNotice with trust_auth_required=true, got %v", joinNotice)
	}
}
