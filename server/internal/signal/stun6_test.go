package signal

import (
	"context"
	"errors"
	"net/netip"
	"slices"
	"testing"
	"time"

	"github.com/R0smontis/farlink/server/internal/auth"
	"github.com/R0smontis/farlink/server/internal/config"
)

func TestIPv6STUNResolution(t *testing.T) {
	var queried []string
	lookup := func(ctx context.Context, network, host string) ([]netip.Addr, error) {
		if _, ok := ctx.Deadline(); !ok || network != "ip6" {
			t.Fatal("expected timeout and AAAA-only lookup")
		}
		queried = append(queried, host)
		switch host {
		case "bad.example":
			return nil, errors.New("temporary DNS failure")
		case "a.example":
			return []netip.Addr{
				netip.MustParseAddr("192.0.2.4"), netip.MustParseAddr("::1"),
				netip.MustParseAddr("fe80::2"), netip.MustParseAddr("fd01::1"),
				netip.MustParseAddr("2001:db8::1"), netip.MustParseAddr("3fff::a"),
				netip.MustParseAddr("2606:4700:49::"),
			}, nil
		case "b.example":
			return []netip.Addr{netip.MustParseAddr("2001:4860:4864:5:8000::1")}, nil
		default:
			t.Fatalf("unexpected hostname %q", host)
			return nil, nil
		}
	}
	input := []string{"turn:wrong:3478", "stun:no-port", "stun:user@bad.example:3478",
		"stun:bad.example:3478", "stun:a.example:3478", "stun:a.example:3478",
		"stun:b.example:19302", "stun:unused:3478"}
	got := resolveSTUN6(t.Context(), input, lookup)
	want := []string{"stun:[2606:4700:49::]:3478", "stun:[2001:4860:4864:5:8000::1]:19302"}
	if !slices.Equal(got, want) || len(queried) != 4 {
		t.Fatalf("endpoints %v, queried %v", got, queried)
	}
	cancelled, cancel := context.WithCancel(t.Context())
	cancel()
	if len(resolveSTUN6(cancelled, input, lookup)) != 0 || len(queried) != 4 {
		t.Fatal("cancelled lookup must not run")
	}
}

func TestIPv6STUNExpiryAndDirectOnly(t *testing.T) {
	cfg := config.Default()
	cfg.StunHost, cfg.TurnHost, cfg.TurnSecret = "main.example", "main.example", "fixture"
	cfg.ExtraStunURLs = []string{"stun:second.example:3478"}
	h := NewHub(cfg, nil)
	now := time.Now()
	v6 := "stun:[2606:4700:49::]:3478"
	h.stun6.current.Store(&stun6Snapshot{[]string{v6}, now.Add(time.Minute)})
	for _, tt := range []struct {
		at        time.Time
		available bool
	}{{now, true}, {now.Add(time.Minute), false}} {
		msg := map[string]any{"turn": "ignored"}
		h.attachSessionICE(msg, "viewer", 1, true, false, tt.at)
		cfg := msg["ice"].(*auth.IceConfig)
		if _, ok := msg["turn"]; ok || len(cfg.Servers) != 1 || msg["direct_only"] != true {
			t.Fatal("direct-only configuration must not acquire relay credentials")
		}
		urls := cfg.Servers[0].URLs
		if len(urls) < 2 || urls[0] != "stun:main.example:3478" || slices.Contains(urls, v6) != tt.available {
			t.Fatalf("unexpected STUN list %v", urls)
		}
	}
}
