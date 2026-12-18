package auth

import (
	"testing"
	"time"

	"github.com/R0smontis/farlink/server/internal/config"
)

func TestBuildIceConfigIncludesDefaultMultiStun(t *testing.T) {
	cfg := config.Default()
	cfg.StunHost = "121.36.93.140"
	cfg.StunPort = 3478
	cfg.TurnHost = "121.36.93.140"
	cfg.TurnPort = 3478
	cfg.TurnSecret = "test-secret"

	ice, legacy := BuildIceConfig(cfg, "dev-1", time.Unix(1700000000, 0))
	if ice == nil || legacy == nil {
		t.Fatalf("expected non-nil ice and legacy turn config")
	}
	if len(ice.Servers) < 2 {
		t.Fatalf("expected stun and turn entries, got %d", len(ice.Servers))
	}
	stuns := ice.Servers[0].URLs
	if len(stuns) < 2 {
		t.Fatalf("expected >= 2 STUN URLs for NAT classification, got %v", stuns)
	}
	if stuns[0] != "stun:121.36.93.140:3478" {
		t.Fatalf("expected primary STUN first, got %q", stuns[0])
	}
	if len(stuns) != 1+len(DefaultExtraStunURLs) {
		t.Fatalf("expected %d STUN URLs, got %d (%v)", 1+len(DefaultExtraStunURLs), len(stuns), stuns)
	}
}

func TestBuildIceConfigHonorsCustomExtraStunAndDeduplicates(t *testing.T) {
	cfg := config.Default()
	cfg.StunHost = "stun.example.com"
	cfg.StunPort = 3478
	cfg.ExtraStunURLs = []string{
		"stun:STUN.EXAMPLE.COM:3478",
		"stun:stun2.example.com:3478",
		"invalid://ignored",
		"stun:stun3.example.com:3478",
	}

	ice, _ := BuildIceConfig(cfg, "dev-2", time.Unix(1700000000, 0))
	stuns := ice.Servers[0].URLs
	if len(stuns) != 3 {
		t.Fatalf("expected 3 deduplicated STUN URLs, got %v", stuns)
	}
	if stuns[0] != "stun:stun.example.com:3478" ||
		stuns[1] != "stun:stun2.example.com:3478" ||
		stuns[2] != "stun:stun3.example.com:3478" {
		t.Fatalf("unexpected STUN list: %v", stuns)
	}
}
