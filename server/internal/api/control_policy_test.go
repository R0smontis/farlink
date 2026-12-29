package api_test

import (
	"testing"
	"time"
)

func TestControlPolicyScopeAndRevision(t *testing.T) {
	e := newTestEnv(t)
	const endpoint = "/api/v1/account/control-policy"
	const devices = "/api/v1/devices"
	owner := e.displayAccount("control-owner")
	other := e.displayAccount("other-owner")
	pc, phone, stranger := e.displayPeer(owner), e.displayPeer(owner), e.displayPeer(other)
	token := func(user int64, p displayPeer) string {
		t.Helper()
		access, _, _, err := e.store.CreateSession(user, p.id, p.key, 600, 3600, time.Now())
		if err != nil {
			t.Fatal(err)
		}
		return access
	}
	a, b, c := token(owner, pc), token(owner, phone), token(other, stranger)
	read := func(access string, allowed bool, revision int) {
		t.Helper()
		code, r := e.httpJSON("GET", devices, access, nil)
		v, ok := r["control_policy"].(map[string]any)
		if code != 200 || !ok || v["allow_multi_control"] != allowed || v["revision"] != float64(revision) {
			t.Fatalf("policy %d: %+v", code, v)
		}
	}
	write := func(access string, body map[string]any, want int) {
		t.Helper()
		code, r := e.httpJSON("PUT", endpoint, access, body)
		if code != want {
			t.Fatalf("update %d != %d: %+v", code, want, r)
		}
	}
	notify := func() {
		t.Helper()
		for _, peer := range []displayPeer{pc, phone} {
			if r := readJSON(t, peer.ws); len(r) != 1 || r["type"] != "account_control_policy_changed" {
				t.Fatal(r)
			}
		}
		stranger.expectQuiet(t)
	}
	read(a, true, 0)
	disable := map[string]any{"allow_multi_control": false, "revision": 0}
	write("", disable, 401)
	for _, bad := range []map[string]any{{}, {"allow_multi_control": "false", "revision": 0}, {"revision": 0}, {"allow_multi_control": true}, {"allow_multi_control": false, "revision": -1}} {
		write(a, bad, 400)
	}
	write(a, disable, 200)
	notify()
	read(b, false, 1)
	read(c, true, 0)
	write(b, map[string]any{"allow_multi_control": true, "revision": 0}, 409)
	read(a, false, 1)
	write(b, map[string]any{"allow_multi_control": true, "revision": 1}, 200)
	notify()
	read(a, true, 2)
	read(c, true, 0)
}
