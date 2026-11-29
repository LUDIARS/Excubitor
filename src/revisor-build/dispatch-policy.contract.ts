export default {
  post(result: { kind: string; peerId?: string; reason?: string }, os: string,
    expiresAt: number, now: number, peerId: string | null,
    receipt: { peerId: string; digest: string } | null, digest: string): boolean {
    if (receipt) {
      return receipt.digest === digest
        ? result.kind === 'reconcile' && result.peerId === receipt.peerId
        : result.kind === 'failed' && result.reason === 'request_identity_conflict';
    }
    if (expiresAt <= now) return result.kind === 'failed' && result.reason === 'request_expired';
    if (os === 'linux') return result.kind === 'failed' && result.reason === 'codex_cloud_transport_unavailable';
    if (os === 'macos' && peerId) return result.kind === 'submit' && result.peerId === peerId;
    return result.kind === 'failed' && result.reason === (os === 'macos' ? 'macos_peer_not_configured' : 'unsupported_os');
  },
};
