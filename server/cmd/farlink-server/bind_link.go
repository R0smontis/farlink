package main

import (
	"errors"
	"flag"
	"fmt"
	"io"
	"net/netip"
	"net/url"
	"strconv"
	"strings"
)

const bindLinkUsage = "usage: farlink-server bind-link --endpoint wss://signal.example.com:9099[/path]"

// bind-link is deliberately offline: listen addresses can be private, reverse
// proxies may publish another port/path, and settings must never transport secrets.
func runBindLink(args []string, out io.Writer) error {
	fs := flag.NewFlagSet("bind-link", flag.ContinueOnError)
	fs.SetOutput(io.Discard) // Never echo an invalid URL (it might contain credentials).
	var endpoint string
	seen := false
	fs.Func("endpoint", "client-facing secure signaling URL", func(s string) error {
		if seen {
			return errors.New("duplicate endpoint")
		}
		seen, endpoint = true, s
		return nil
	})
	err := fs.Parse(args)
	if errors.Is(err, flag.ErrHelp) {
		_, err = fmt.Fprintln(out, bindLinkUsage)
		return err
	}
	if err != nil || fs.NArg() != 0 || !seen {
		return errors.New(bindLinkUsage)
	}
	link, err := canonicalBindLink(endpoint)
	if err != nil {
		return err
	}
	_, err = fmt.Fprintln(out, link)
	return err
}

func canonicalBindLink(raw string) (string, error) {
	// This portable subset is stricter than manual endpoint settings.
	// MiniRTC stores the normalized host and path in a 256-byte C buffer.
	if len(raw) > 280 || strings.ContainsAny(raw, "%?#@\\") {
		return "", errors.New("bind-link requires a plain secure signaling URL without credentials, escapes, query or fragment")
	}
	for i := 0; i < len(raw); i++ {
		if raw[i] <= 32 || raw[i] >= 127 {
			return "", errors.New("bind-link requires an ASCII signaling URL without whitespace")
		}
	}
	u, err := url.Parse(raw)
	if err != nil || (u.Scheme != "wss" && u.Scheme != "https") || u.Host == "" || u.User != nil {
		return "", errors.New("bind-link requires an absolute wss:// or https:// signaling URL")
	}

	host := strings.ToLower(u.Hostname())
	if strings.HasPrefix(u.Host, "[") {
		ip, err := netip.ParseAddr(host)
		if err != nil || !ip.Is6() {
			return "", errors.New("invalid bracketed IPv6 address")
		}
		host = "[" + host + "]"
	} else if !validBindHostname(host) {
		return "", errors.New("invalid signaling hostname or IPv4 address")
	}

	port := 443
	if p := u.Port(); p != "" {
		port, err = strconv.Atoi(p)
		if err != nil || port < 1 || port > 65535 {
			return "", errors.New("signaling port must be between 1 and 65535")
		}
	} else if strings.HasSuffix(u.Host, ":") {
		return "", errors.New("empty signaling port")
	}

	path := u.Path
	if path == "/" {
		path = ""
	}
	if path != "" {
		for _, segment := range strings.Split(strings.TrimSuffix(path[1:], "/"), "/") {
			if segment == "" || segment == "." || segment == ".." ||
				strings.Trim(segment, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~") != "" {
				return "", errors.New("use a signaling path with plain, unreserved segments")
			}
		}
	}
	if len(host)+len(path) > 255 {
		return "", errors.New("signaling hostname and path together cannot exceed 255 bytes")
	}
	return "wss://" + host + ":" + strconv.Itoa(port) + path, nil
}

func validBindHostname(host string) bool {
	if len(host) == 0 || len(host) > 253 {
		return false
	}
	if strings.Trim(host, "0123456789.") == "" {
		ip, err := netip.ParseAddr(host)
		return err == nil && ip.Is4()
	}
	for _, label := range strings.Split(host, ".") {
		if len(label) == 0 || len(label) > 63 || label[0] == '-' || label[len(label)-1] == '-' ||
			strings.Trim(label, "abcdefghijklmnopqrstuvwxyz0123456789-") != "" {
			return false
		}
	}
	return true
}
