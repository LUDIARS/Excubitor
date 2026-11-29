export default {
  post(result: boolean, request: { requestId: string; headSha: string; shardId: string; nonce: string },
    digest: string, received: Record<string, unknown>): boolean {
    return result === (
      received.requestId === request.requestId && received.headSha === request.headSha &&
      received.shardId === request.shardId && received.nonce === request.nonce && received.requestDigest === digest
    );
  },
};
