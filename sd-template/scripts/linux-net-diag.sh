#!/bin/sh
set -u

printf '=== ScriptKnife Read-Only Linux Network Diagnostics ===\n'
printf 'Host: %s\n' "$(hostname 2>/dev/null || uname -n)"
printf 'Timestamp (UTC): %s\n' "$(date -u '+%Y-%m-%dT%H:%M:%SZ' 2>/dev/null || date)"

if [ -n "${IFACE:-}" ]; then
  printf 'Interface Filter: %s\n' "$IFACE"
fi

printf '\n--- IP Addresses ---\n'
if command -v ip >/dev/null 2>&1; then
  if [ -n "${IFACE:-}" ]; then
    ip -brief addr show dev "$IFACE" 2>/dev/null || ip addr show dev "$IFACE"
  else
    ip -brief addr show 2>/dev/null || ip addr show
  fi
elif command -v ifconfig >/dev/null 2>&1; then
  if [ -n "${IFACE:-}" ]; then
    ifconfig "$IFACE"
  else
    ifconfig
  fi
else
  printf 'Neither ip nor ifconfig is available.\n'
fi

printf '\n--- Routing Table ---\n'
if command -v ip >/dev/null 2>&1; then
  if [ -n "${IFACE:-}" ]; then
    ip route show dev "$IFACE"
  else
    ip route show
  fi
else
  printf 'ip route is not available.\n'
fi

printf '\n--- DNS Configuration (/etc/resolv.conf) ---\n'
if [ -r /etc/resolv.conf ]; then
  grep -E '^(nameserver|search|domain)' /etc/resolv.conf || cat /etc/resolv.conf
else
  printf '/etc/resolv.conf is not readable.\n'
fi
