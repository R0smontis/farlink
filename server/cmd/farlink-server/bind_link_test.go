package main

import (
	"bytes"
	"strings"
	"testing"
)

func TestBindLink(t *testing.T) {
	// These are literal URLs to paste in the client; do not URL-encode them again.
	for _, tc := range []struct{ input, want string }{
		{"https://EXAMPLE.test/sig", "wss://example.test:443/sig"},
		{"wss://signal.example:9099/", "wss://signal.example:9099"},
		{"WSS://lan-host:1", "wss://lan-host:1"},
		{"wss://192.0.2.1:65535/a-._~/B/", "wss://192.0.2.1:65535/a-._~/B/"},
		{"wss://[2001:0DB8:0:0::1]:9443/proxy/rtc", "wss://[2001:0db8:0:0::1]:9443/proxy/rtc"},
		{"wss://[::ffff:192.0.2.1]", "wss://[::ffff:192.0.2.1]:443"},
		{"wss://h/" + strings.Repeat("x", 253), "wss://h:443/" + strings.Repeat("x", 253)},
	} {
		var out bytes.Buffer
		if err := runBindLink([]string{"--endpoint", tc.input}, &out); err != nil || out.String() != tc.want+"\n" {
			t.Errorf("%q: output %q, error %v; want %q", tc.input, out.String(), err, tc.want)
		}
	}
}

func TestBindLinkRejectsNonPortableEndpoints(t *testing.T) {
	for _, raw := range []string{
		"", "example.test:9099", "ws://example.test", "http://example.test", "ftp://example.test", "wss://",
		"wss://signal:0", "wss://signal:", "wss://signal:65536", "wss://signal:+9", "wss://signal:one",
		"wss://user:password@signal", "wss://signal/a?token=secret", "wss://signal?", "wss://signal/#",
		"wss://signal//a", "wss://signal/a/../b", "wss://signal/.", "wss://signal/a//", "wss://signal/a%2fb",
		"wss://part_under.example", "wss://a-.example", "wss://-a.example", "wss://a..example", "wss://a.example.",
		"wss://[example.test]", "wss://[::1%25eth0]", "wss://2001:db8::1", "wss://010.1.1.1", "wss://127.1",
		"wss://123", "wss://256.1.1.1", "wss://h/" + strings.Repeat("x", 254), "wss://" + strings.Repeat("a", 64),
		"wss://K.example", "wss://example/台", "wss://example/a\\b", "wss://h/a b", "wss://h/\x00",
		" wss://example", "wss://example\n",
	} {
		var out bytes.Buffer
		err := runBindLink([]string{"--endpoint", raw}, &out)
		if err == nil || out.Len() != 0 {
			t.Errorf("accepted invalid input %q (output %q)", raw, out.String())
		} else if strings.Contains(err.Error(), "password") || strings.Contains(err.Error(), "secret") {
			t.Errorf("error reflected credentials: %v", err)
		}
	}
}

func TestBindLinkUsage(t *testing.T) {
	for _, args := range [][]string{
		nil, {"--listen", ":9099"}, {"--endpoint"}, {"--endpoint", "wss://a", "extra"}, {"--endpoint", "wss://a", "--endpoint", "wss://b"},
	} {
		var out bytes.Buffer
		if err := runBindLink(args, &out); err == nil || out.Len() != 0 {
			t.Errorf("expected usage error for %q; got %q, %v", args, out.String(), err)
		}
	}
	var out bytes.Buffer
	if err := runBindLink([]string{"--help"}, &out); err != nil || !strings.Contains(out.String(), "--endpoint") {
		t.Error("missing bind-link help")
	}
}
