package api_test

import (
	"crypto/ed25519"
	"encoding/hex"
	"encoding/json"
	"github.com/R0smontis/farlink/server/internal/store"
	"maps"
	"reflect"
	"strconv"
	"strings"
	"testing"
	"time"
)

func (p displayPeer) endControl(to displayPeer, handles []string, ts int64) map[string]any {
	nonce := strings.Repeat("73", 32)
	parts := []string{"farlink.control-disconnect.v1", p.id, to.id, p.key, to.key, nonce, strconv.FormatInt(ts, 10)}
	transcript, _ := json.Marshal(append(parts, handles...))
	return map[string]any{"type": "control_disconnect", "from": p.id, "to": to.id, "from_key": p.key, "to_key": to.key,
		"handles": handles, "nonce": nonce, "time": ts, "signature": hex.EncodeToString(ed25519.Sign(p.priv, transcript))}
}

func TestControlActivityBoundRecipientsOnly(t *testing.T) {
	e := newTestEnv(t)
	user := e.displayAccount("owner")
	host, observer, controller := e.displayPeer(user), e.displayPeer(user), e.displayPeer(user)
	outsider := e.displayPeer(e.displayAccount("another"))
	sendJSON(t, outsider.ws, map[string]any{"type": "presence_subscribe", "devices": []string{host.id}})
	if r := readJSON(t, outsider.ws); r["type"] != "presence" {
		t.Fatal(r)
	}
	sendJSON(t, host.ws, map[string]any{"type": "control_activity", "from": outsider.id, "can_manage": true, "sessions": []any{
		map[string]any{"handle": strings.Repeat("a", 64), "device_id": controller.id, "watch_only": false, "elapsed_seconds": 14, "can_disconnect": true, "name": "private", "ticket": 123},
		map[string]any{"handle": strings.Repeat("b", 64), "device_id": outsider.id, "watch_only": true, "elapsed_seconds": 22},
	}})
	for _, peer := range []displayPeer{observer, controller} {
		r := readJSON(t, peer.ws)
		if r["type"] != "account_control_activity" || r["host_id"] != host.id || r["host_key"] != host.key || r["to"] != peer.id || r["to_key"] != peer.key || r["can_manage"] != true {
			t.Fatalf("wrong scope: %v", r)
		}
		rows := r["sessions"].([]any)
		mine, other := rows[0].(map[string]any), rows[1].(map[string]any)
		if len(rows) != 2 || mine["device_id"] != controller.id || other["device_id"] != "" || mine["ticket"] != nil || mine["name"] != nil || other["can_disconnect"] != false {
			t.Fatalf("unsafe report: %v", rows)
		}
	}
	host.expectQuiet(t)
	outsider.expectQuiet(t)
}

func TestControlDisconnectScopedToAuthorizedHandles(t *testing.T) {
	e := newTestEnv(t)
	owner := e.displayAccount("owner")
	host, mac, tablet := e.displayPeer(owner), e.displayPeer(owner), e.displayPeer(owner)
	outsider := e.displayPeer(e.displayAccount("another"))
	handles := []string{strings.Repeat("1", 64), strings.Repeat("2", 64)}
	now := time.Now().Unix()
	valid := mac.endControl(host, handles, now)
	bad := maps.Clone(valid)
	bad["handles"] = []string{strings.Repeat("3", 64)}
	for _, m := range []map[string]any{bad, mac.endControl(host, nil, now), mac.endControl(host, []string{"*"}, now), mac.endControl(host, handles, now-60), mac.endControl(host, []string{handles[0], handles[0]}, now)} {
		sendJSON(t, mac.ws, m)
	}
	sendJSON(t, outsider.ws, outsider.endControl(host, handles, now))
	outsider.expectQuiet(t)
	sendJSON(t, tablet.ws, valid)
	tablet.expectQuiet(t)
	mac.expectQuiet(t)
	host.expectQuiet(t)
	extra := maps.Clone(valid)
	extra["action"] = "unexpected"
	sendJSON(t, mac.ws, extra)
	got := readJSON(t, host.ws)
	want, _ := json.Marshal(valid)
	var expected map[string]any
	if err := json.Unmarshal(want, &expected); err != nil || !reflect.DeepEqual(got, expected) {
		t.Fatalf("wrong action %v", got)
	}
	sendJSON(t, mac.ws, valid)
	mac.expectQuiet(t)
	host.expectQuiet(t)
}

func TestControlDisconnectRevokedTrust(t *testing.T) {
	e := newTestEnv(t)
	owner := e.displayAccount("owner")
	host, phone := e.displayPeer(owner), e.displayPeer(owner)
	if _, err := e.store.UpsertAccountDevice(store.AccountDevice{UserID: owner, DeviceID: phone.id, PublicKey: phone.key, AutoTrustEnabled: false}, time.Now()); err != nil {
		t.Fatal(err)
	}
	sendJSON(t, phone.ws, phone.endControl(host, []string{strings.Repeat("1", 64)}, time.Now().Unix()))
	phone.expectQuiet(t)
	host.expectQuiet(t)
	sendJSON(t, host.ws, map[string]any{"type": "control_activity", "sessions": []any{map[string]any{"handle": strings.Repeat("a", 64), "watch_only": false, "elapsed_seconds": 0}}, "can_manage": true})
	if r := readJSON(t, phone.ws); r["can_manage"] != false {
		t.Fatal(r)
	}
}

func TestTakeoverOnlyForWaitingControllerOnExclusiveAccount(t *testing.T) {
	e := newTestEnv(t)
	owner := e.displayAccount("exclusive")
	host, old, next := e.displayPeer(owner), e.displayPeer(owner), e.displayPeer(owner)
	active, pending := strings.Repeat("1", 64), strings.Repeat("2", 64)
	sendJSON(t, host.ws, map[string]any{"type": "control_activity", "can_manage": true, "sessions": []any{
		map[string]any{"handle": active, "device_id": old.id, "watch_only": false, "elapsed_seconds": 10, "can_disconnect": true},
		map[string]any{"handle": pending, "device_id": next.id, "pending": true, "watch_only": false, "elapsed_seconds": 1, "can_disconnect": false},
	}})
	if rows := readJSON(t, old.ws)["sessions"].([]any); len(rows) != 1 {
		t.Fatal(rows)
	}
	if rows := readJSON(t, next.ws)["sessions"].([]any); len(rows) != 2 || rows[1].(map[string]any)["pending"] != true {
		t.Fatal(rows)
	}
	request := func(n string) map[string]any {
		ts := time.Now().Unix()
		m := next.endControl(host, []string{active}, ts)
		m["takeover"] = pending
		m["nonce"] = strings.Repeat(n, 64)
		transcript, _ := json.Marshal([]string{"farlink.control-takeover.v1", next.id, host.id, next.key, host.key, m["nonce"].(string), strconv.FormatInt(ts, 10), pending, active})
		m["signature"] = hex.EncodeToString(ed25519.Sign(next.priv, transcript))
		return m
	}
	sendJSON(t, next.ws, request("3"))
	next.expectQuiet(t)
	host.expectQuiet(t)
	if _, ok, err := e.store.SetControlPolicy(owner, false, 0); err != nil || !ok {
		t.Fatal(err)
	}
	stripped := request("4")
	delete(stripped, "takeover")
	sendJSON(t, next.ws, stripped)
	changed := request("5")
	changed["takeover"] = strings.Repeat("e", 64)
	sendJSON(t, next.ws, changed)
	next.expectQuiet(t)
	host.expectQuiet(t)
	sendJSON(t, next.ws, request("6"))
	if r := readJSON(t, host.ws); r["takeover"] != pending || r["from"] != next.id || r["handles"].([]any)[0] != active {
		t.Fatal(r)
	}
}
