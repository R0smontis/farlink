package store

import (
	"errors"
	"testing"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
)

func TestRouterCodeExpiryRotationAndNeighborRollback(t *testing.T) {
	s, err := Open(":memory:")
	if err != nil {
		t.Fatal(err)
	}
	defer s.Close()
	now := time.Unix(1800000000, 0)
	user, err := s.CreateUser("owner", "login-test-only", false, now)
	if err != nil {
		t.Fatal(err)
	}
	issue := func() string {
		t.Helper()
		code, _, err := s.CreateRouterBindCode(user.ID, now)
		if err != nil {
			t.Fatal(err)
		}
		return code
	}
	old, code := issue(), issue()
	if _, _, err := s.RegisterRouter(0, old, "test", "", "", now); !errors.Is(err, ErrNotFound) {
		t.Fatalf("superseded code returned %v", err)
	}
	if _, _, err := s.RegisterRouter(0, code, "test", "", "", now.Add(10*time.Minute)); !errors.Is(err, ErrNotFound) {
		t.Fatalf("expired code returned %v", err)
	}
	code = issue()
	if _, _, err := s.RegisterRouter(0, code, "", "", "", now); !errors.Is(err, ErrInvalidRouter) {
		t.Fatalf("empty identity returned %v", err)
	}
	id, token, err := s.RegisterRouter(0, code, "test", "", "", now)
	if err != nil {
		t.Fatal(err)
	}
	if _, _, err := s.RegisterRouter(0, code, "test2", "", "", now); !errors.Is(err, ErrNotFound) {
		t.Fatalf("consumed code returned %v", err)
	}
	mac := "02:01:02:03:04:05"
	host := RouterLANHost{MAC: mac, IP: "192.168.1.10", Hostname: "desk"}
	hash := auth.HashToken(token)
	if err := s.SyncRouterLANHosts(id, hash, []RouterLANHost{host}, now); err != nil {
		t.Fatal(err)
	}
	bad := RouterLANHost{MAC: mac, IP: "192.168.1.123", Hostname: "overwrite"}
	if err := s.SyncRouterLANHosts(id, hash, []RouterLANHost{bad, bad}, now); err == nil {
		t.Fatal("duplicate MAC accepted")
	}
	routers, err := s.ListRouters(user.ID)
	if err != nil || len(routers) != 1 || len(routers[0].LANHosts) != 1 || routers[0].LANHosts[0].IP != host.IP {
		t.Fatalf("invalid report destroyed previous snapshot: %+v %v", routers, err)
	}
	newID, newToken, err := s.RegisterRouter(user.ID, "", "test", "new name", "", now)
	if err != nil || newID != id || token == newToken {
		t.Fatal("re-registration must preserve ID and rotate credentials")
	}
	if err := s.SyncRouterLANHosts(id, hash, []RouterLANHost{}, now); !errors.Is(err, ErrNotFound) {
		t.Fatalf("retired credential changed LAN hosts: %v", err)
	}
	if err := s.SyncRouterLANHosts(id, auth.HashToken(newToken), []RouterLANHost{}, now); err != nil {
		t.Fatal(err)
	}
	matched, err := s.WakeCandidates(user.ID, id, mac)
	if err != nil || len(matched) != 1 || matched[id].Known || matched[id].Name != "new name" {
		t.Fatalf("empty snapshot did not clear MAC match: %v %v", matched, err)
	}
}
