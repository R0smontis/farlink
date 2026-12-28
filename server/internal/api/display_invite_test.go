package api_test

import (
	"crypto/ed25519"
	"encoding/hex"
	"encoding/json"
	"maps"
	"reflect"
	"slices"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/gorilla/websocket"

	"github.com/R0smontis/farlink/server/internal/store"
)

type displayPeer struct {
	ws      *websocket.Conn
	id, key string
	priv    ed25519.PrivateKey
}

func (e *testEnv) displayAccount(name string) int64 {
	e.t.Helper()
	u, err := e.store.CreateUser(name, "test-password", false, time.Now())
	if err != nil {
		e.t.Fatal(err)
	}
	return u.ID
}

func (e *testEnv) displayPeer(userID int64) displayPeer {
	e.t.Helper()
	ws := e.dialWS()
	key, priv := genEd25519(e.t)
	id, _, login := deviceKeyLogin(e.t, ws, "", key, priv)
	if !slices.Contains(login["capabilities"].([]any), any("display_invite_v1")) {
		e.t.Fatal("missing display_invite_v1")
	}
	if userID != 0 {
		_, err := e.store.UpsertAccountDevice(store.AccountDevice{
			UserID: userID, DeviceID: id, PublicKey: key, AutoTrustEnabled: true,
		}, time.Now())
		if err != nil {
			e.t.Fatal(err)
		}
		e.hub.RefreshAccountBinding(key)
	}
	return displayPeer{ws, id, key, priv}
}

func (p displayPeer) invite(to displayPeer, nonce string, ts int64) map[string]any {
	data, _ := json.Marshal([]string{
		"farlink.display-invite.v1", p.id, to.id, p.key, to.key, nonce, strconv.FormatInt(ts, 10),
	})
	return map[string]any{
		"type": "display_invite", "from": p.id, "to": to.id, "from_key": p.key, "to_key": to.key,
		"nonce": nonce, "time": float64(ts), "signature": hex.EncodeToString(ed25519.Sign(p.priv, data)),
	}
}

func (p displayPeer) expectResult(t *testing.T, msg map[string]any, status string) {
	t.Helper()
	sendJSON(t, p.ws, msg)
	want := map[string]any{
		"type": "display_invite_result", "nonce": msg["nonce"], "to": msg["to"], "status": status,
	}
	if got := readJSON(t, p.ws); !reflect.DeepEqual(got, want) {
		t.Fatalf("result = %v, want %v", got, want)
	}
}

// A subsequent request on this socket lets us check for queued messages without a timeout.
func (p displayPeer) expectQuiet(t *testing.T) {
	t.Helper()
	sendJSON(t, p.ws, map[string]any{"type": "recent_connections_presence"})
	if got := readJSON(t, p.ws); got["type"] != "presence" {
		t.Fatalf("unexpected message for %s: %v", p.id, got)
	}
}

func TestDisplayInviteUnicast(t *testing.T) {
	env := newTestEnv(t)
	user := env.displayAccount("alice")
	mac, tablet, phone := env.displayPeer(user), env.displayPeer(user), env.displayPeer(user)
	now := time.Now().Unix()
	invite := mac.invite(tablet, strings.Repeat("ab", 32), now)
	request := maps.Clone(invite)
	request["password"] = "never forward"
	request["remote_user_id"] = phone.id
	mac.expectResult(t, request, "sent")
	mac.expectResult(t, mac.invite(phone, strings.Repeat("cd", 32), now), "rate_limited")
	if got := readJSON(t, tablet.ws); !reflect.DeepEqual(got, invite) {
		t.Fatalf("forwarded = %v, want %v", got, invite)
	}
	phone.expectQuiet(t)
	tablet.expectQuiet(t)

	// A replacement socket for the same sender cannot replay the signed invite.
	mac.ws = env.dialWS()
	deviceKeyLogin(t, mac.ws, mac.id, mac.key, mac.priv)
	if got := readJSON(t, tablet.ws); got["type"] != "presence_update" || got["id"] != mac.id || got["online"] != true {
		t.Fatalf("expected Mac reconnect, got %v", got)
	}
	mac.expectResult(t, invite, "rate_limited")
	tablet.expectQuiet(t)
	if env.hub.Stats().ActiveConnectionCount != 0 {
		t.Fatal("invitation created a session")
	}
}

func TestDisplayInviteInvalidRequests(t *testing.T) {
	env := newTestEnv(t)
	user := env.displayAccount("alice")
	mac, phone := env.displayPeer(user), env.displayPeer(user)
	now := time.Now().Unix()
	nonce := strings.Repeat("ab", 32)
	valid := mac.invite(phone, nonce, now)
	// Even a properly signed invite cannot be submitted on a different connection.
	sendJSON(t, phone.ws, valid)
	phone.expectQuiet(t)
	for _, bad := range []map[string]any{
		mac.invite(phone, nonce, now-31),
		mac.invite(phone, nonce, now+60),
		mac.invite(phone, strings.Repeat("z", 64), now),
		mac.invite(phone, nonce[:62], now),
		mac.invite(mac, nonce, now),
	} {
		sendJSON(t, mac.ws, bad)
	}
	for field, value := range map[string]any{
		"from": 123456789, "to": "12345678x", "from_key": phone.key, "to_key": mac.key,
		"nonce": strings.Repeat("cd", 32), "time": float64(now) + 0.5, "signature": strings.Repeat("0", 128),
	} {
		bad := maps.Clone(valid)
		bad[field] = value
		sendJSON(t, mac.ws, bad)
	}
	mac.expectQuiet(t)
	phone.expectQuiet(t)
	mac.expectResult(t, valid, "sent")
	if got := readJSON(t, phone.ws); !reflect.DeepEqual(got, valid) {
		t.Fatalf("unexpected invite: %v", got)
	}
}

func TestDisplayInviteRequiresCurrentTrust(t *testing.T) {
	env := newTestEnv(t)
	alice, bob := env.displayAccount("alice"), env.displayAccount("bob")
	phone, mac := env.displayPeer(alice), env.displayPeer(alice)
	disabled := false
	disable := func(p displayPeer) {
		t.Helper()
		if _, err := env.store.UpdateAccountDevice(alice, p.id, store.AccountDevicePatch{AutoTrustEnabled: &disabled}, time.Now()); err != nil {
			t.Fatal(err)
		}
	}
	denied := func(from, to displayPeer) {
		t.Helper()
		from.expectResult(t, from.invite(to, strings.Repeat("12", 32), time.Now().Unix()), "unavailable")
	}
	denied(env.displayPeer(bob), phone)
	denied(env.displayPeer(0), phone)
	revoked := env.displayPeer(alice)
	if _, err := env.store.DeleteAccountDevice(alice, revoked.id); err != nil {
		t.Fatal(err)
	}
	denied(revoked, phone)
	wrong := phone
	wrong.key = mac.key
	denied(env.displayPeer(alice), wrong)
	disable(mac)
	denied(mac, phone)
	disable(phone)
	denied(env.displayPeer(alice), phone)
	phone.expectQuiet(t)
}

func TestDisplayInviteOfflineAndChangedIdentity(t *testing.T) {
	env := newTestEnv(t)
	user := env.displayAccount("alice")
	mac, other, tablet := env.displayPeer(user), env.displayPeer(user), env.displayPeer(user)
	_ = tablet.ws.Close()
	if got := readJSON(t, mac.ws); got["type"] != "presence_update" || got["id"] != tablet.id || got["online"] != false {
		t.Fatalf("expected tablet offline, got %v", got)
	}
	mac.expectResult(t, mac.invite(tablet, strings.Repeat("01", 32), time.Now().Unix()), "offline")
	otherOffline := readJSON(t, other.ws)
	if otherOffline["type"] != "presence_update" {
		t.Fatalf("unexpected notification: %v", otherOffline)
	}
	// The socket is still open, but its old ID/key must no longer receive invitations.
	sendJSON(t, mac.ws, map[string]any{"type": "login", "user_id": "cli"})
	if got := readJSON(t, mac.ws); got["status"] != "success" {
		t.Fatalf("re-login: %v", got)
	}
	other.expectResult(t, other.invite(mac, strings.Repeat("02", 32), time.Now().Unix()), "offline")
	mac.expectQuiet(t)
}
