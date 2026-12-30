package store

import (
	"errors"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
)

func TestWakeAssignmentLifecycle(t *testing.T) {
	path := filepath.Join(t.TempDir(), "server.db")
	open := func() *Store {
		t.Helper()
		s, err := Open(path)
		if err != nil {
			t.Fatal(err)
		}
		return s
	}
	s := open()
	defer func() { s.Close() }()
	now := time.Now()
	run := func(sql string, args ...any) {
		t.Helper()
		if _, err := s.db.Exec(sql, args...); err != nil {
			t.Fatal(err)
		}
	}
	run(`INSERT INTO users (id,username,password_hash,created_at,updated_at) VALUES(1,'home','',1,1),(2,'guest','',1,1);
		INSERT INTO signal_devices(device_id,public_key,password_hash,last_seen,created_at) VALUES('123456789','guest-key','',1,1);`)
	const device = "123456789"
	const mac = "02:12:34:56:78:90"
	attach := func() {
		t.Helper()
		_, err := s.UpsertAccountDevice(AccountDevice{UserID: 2, DeviceID: device, PublicKey: "guest-key", Fingerprint: "test", WakeMAC: mac}, now)
		if err != nil {
			t.Fatal(err)
		}
	}
	attach()
	id, token, err := s.RegisterRouter(1, "", "home-router", "Test", "", now)
	if err != nil {
		t.Fatal(err)
	}
	scope := WakeAssignment{MAC: mac, Account: " GUEST ", RequestID: strings.Repeat("b", 32)}
	sync := func(want int) {
		t.Helper()
		active, err := s.SyncRouterReport(id, auth.HashToken(token), []RouterLANHost{}, []WakeAssignment{scope}, now)
		if err != nil || len(active) != want {
			t.Fatalf("active=%v, err=%v", active, err)
		}
	}
	allow := func() {
		t.Helper()
		user, dev, err := s.ResolveWakeTarget("Guest", mac, scope.RequestID)
		if err != nil || user != 2 || dev != device {
			t.Fatalf("wrong target %d %s %v", user, dev, err)
		}
		if err := s.SetWakeApproval(user, dev, mac, scope.RequestID, true); err != nil {
			t.Fatal(err)
		}
	}
	check := func(allowed bool) {
		t.Helper()
		candidates, err := s.WakeCandidatesForDevice(2, "", mac, device)
		if err != nil || (candidates[id].AssignmentID == scope.RequestID) != allowed {
			t.Fatalf("wrong assignment %v, %v", candidates, err)
		}
		ids, err := s.RouterIDs(2)
		if err != nil || (len(ids) == 1) != allowed {
			t.Fatal("incorrect route presence")
		}
		if routes, err := s.WakeCandidates(1, "", mac); err != nil || len(routes) != 0 {
			t.Fatal("primary account fallback included reserved target")
		}
	}
	sync(0)
	check(false)
	allow()
	sync(1)
	check(true)
	if err := s.Close(); err != nil {
		t.Fatal(err)
	}
	s = open()
	check(true)
	for _, invalid := range [][]WakeAssignment{{scope, scope}, {{Account: "x", MAC: mac, RequestID: scope.RequestID}}, {{Account: "guest", MAC: mac, RequestID: ""}}} {
		if _, err := s.SyncRouterReport(id, auth.HashToken(token), []RouterLANHost{}, invalid, now); err == nil {
			t.Fatal("invalid report accepted")
		}
		check(true)
	}
	if _, err := s.SyncRouterReport(id, auth.HashToken(token), []RouterLANHost{{MAC: mac, IP: "192.0.2.10"}}, []WakeAssignment{scope}, now); err == nil {
		t.Fatal("overlapping scopes")
	}
	check(true)
	run("UPDATE users SET disabled=1 WHERE id=2")
	check(false)
	run("UPDATE users SET disabled=0 WHERE id=2")
	run("UPDATE account_devices SET wake_mac=''")
	check(false)
	run("UPDATE account_devices SET wake_mac=?", mac)
	run("UPDATE signal_devices SET public_key='other'")
	check(false)
	run("UPDATE signal_devices SET public_key='guest-key'")
	run("DELETE FROM account_devices WHERE user_id=2")
	attach()
	check(false)
	allow()
	check(true)
	old := token
	_, token, err = s.RegisterRouter(1, "", "home-router", "", "", now)
	if err != nil {
		t.Fatal(err)
	}
	if _, err = s.SyncRouterReport(id, auth.HashToken(old), []RouterLANHost{}, []WakeAssignment{scope}, now); !errors.Is(err, ErrNotFound) {
		t.Fatal("stale socket updated a grant")
	}
	sync(0)
	check(false)
	allow()
	if err = s.DeleteRouter(1, id); err != nil {
		t.Fatal(err)
	}
	if _, _, err = s.ResolveWakeTarget("guest", mac, scope.RequestID); !errors.Is(err, ErrNotFound) {
		t.Fatal("deleted router still resolves")
	}
}
