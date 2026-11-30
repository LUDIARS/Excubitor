import { useEffect, useState } from 'react';
import { fetchPeers, type PeerView } from '../lib/api';
import {
  deleteVaultEntry,
  fetchVaultShared,
  fetchVaultStatus,
  saveSharedVaultEntry,
  saveVaultBindings,
  saveVaultEntry,
  saveVaultOverrides,
  saveVaultSource,
  saveVaultProject,
  saveVaultVisibility,
  type SharedVaultEntry,
  type VaultStatus,
} from '../lib/vault';

/**
 * Vault (Infisical の置き換え)。本社で値を持ち、サービスごとに「使用する環境変数」を紐付ける。
 * 拠点は取得元 (本社のピア) を選ぶだけで、起動時に本社から受け取る。
 * 共有マークが付いた値を表示・編集できる。
 */
export function VaultCard() {
  const [status, setStatus] = useState<VaultStatus | null>(null);
  const [peers, setPeers] = useState<PeerView[]>([]);
  const [name, setName] = useState('');
  const [value, setValue] = useState('');
  const [editingShared, setEditingShared] = useState<string | null>(null);
  const [shared, setShared] = useState<{ project: string; entries: SharedVaultEntry[] } | null>(null);
  const [sharedRevision, setSharedRevision] = useState(0);
  const [bindCode, setBindCode] = useState('');
  const [bindNames, setBindNames] = useState('');
  const [overrideCode, setOverrideCode] = useState('');
  const [overrideNames, setOverrideNames] = useState('');
  const [message, setMessage] = useState<{ ok: boolean; text: string } | null>(null);
  const [busy, setBusy] = useState(false);
  const [project, setProject] = useState('');
  const [projectId, setProjectId] = useState('');
  const [projectName, setProjectName] = useState('');

  const load = async () => {
    const [nextStatus, nextPeers] = await Promise.all([fetchVaultStatus(), fetchPeers().catch(() => [])]);
    setStatus(nextStatus);
    setPeers(nextPeers);
  };

  useEffect(() => { void load().catch((err: Error) => setMessage({ ok: false, text: err.message })); }, []);
  useEffect(() => {
    let active = true;
    void fetchVaultShared(project || undefined).then(({ entries }) => {
      if (active) setShared({ project, entries });
    }).catch((err: Error) => {
      if (active) setMessage({ ok: false, text: err.message });
    });
    return () => { active = false; };
  }, [project, sharedRevision]);

  const run = async (action: () => Promise<string>) => {
    setBusy(true);
    setMessage(null);
    try {
      setMessage({ ok: true, text: await action() });
      setSharedRevision((revision) => revision + 1);
      await load();
    } catch (err) {
      setMessage({ ok: false, text: (err as Error).message });
    } finally {
      setBusy(false);
    }
  };

  if (!status) return <section className="config-card"><h2>Vault</h2><p>読み込み中…</p></section>;

  const splitNames = (text: string) => text.split(/[\s,]+/).map((part) => part.trim()).filter(Boolean);
  const selected = project ? status.projects.find((p) => p.id === project) : status;
  const sharedValues = new Map((shared?.project === project ? shared.entries : []).map((entry) => [entry.name, entry.value]));
  const sharedEdit = editingShared === name && selected?.entries.some((entry) => entry.name === name && entry.visibility === 'shared');

  return (
    <section className="config-card">
      <h2>Vault (環境変数)</h2>
      <p className="muted">
        値は暗号化して保存し、サービス起動時にだけ env として渡す (鍵の保管: {status.keystore === 'dpapi' ? 'Windows DPAPI' : '0600 ファイル'})。
        「共有」マークを付けると AI がその値を読み書きできます。公開 ID や資格情報を含まない URL などに使い、鍵やパスワードは機密のまま扱います。
      </p>

      <h3>取得元</h3>
      <label title="本社は「この拠点が本社」のまま。拠点は本社のピアを選ぶと、起動時に本社から受け取り、本社に届かないときは前回の控えを使う">
        <select
          value={status.source_peer_id ?? ''}
          disabled={busy}
          onChange={(event) => void run(async () => {
            await saveVaultSource(event.target.value || null);
            return '取得元を保存しました';
          })}
        >
          <option value="">この拠点が本社 (自分の Vault を使う)</option>
          {peers.map((peer) => <option key={peer.id} value={peer.id}>{peer.name} から受け取る</option>)}
        </select>
      </label>
      {status.cached_services.length > 0 && (
        <p className="muted">
          控え: {status.cached_services.map((entry) => `${entry.code} (${new Date(entry.fetched_at).toLocaleString()})`).join(', ')}
        </p>
      )}

      {status.source_peer_id && (
        <>
          <h3>拠点の上書き</h3>
          <p className="muted">本社から受け取る値のうち、ここに挙げた名前だけ共有Vaultの値 (この拠点) を使う。値が未登録なら起動を止める。本社へは送らない。</p>
          <table className="config-table">
            <thead><tr><th>サービス</th><th>上書きする環境変数</th></tr></thead>
            <tbody>
              {Object.entries(status.overrides ?? {}).map(([code, names]) => (
                <tr key={code}>
                  <td><code>{code}</code></td>
                  <td>{names.map((entry) => (
                    <span key={entry.name} className={entry.present ? '' : 'error'} title={entry.present ? '登録済み' : '値が未登録 (このままだと起動を止める)'}>
                      {entry.name}{entry.present ? '' : ' (未登録)'}{' '}
                    </span>
                  ))}</td>
                </tr>
              ))}
            </tbody>
          </table>
          <div className="config-row">
            <input placeholder="サービスコード" value={overrideCode} onChange={(event) => setOverrideCode(event.target.value)} />
            <input placeholder="DATABASE_URL, FRONTEND_URL" value={overrideNames} onChange={(event) => setOverrideNames(event.target.value)} title="空にして保存すると上書きを外す" />
            <button
              disabled={busy || !overrideCode.trim()}
              title="このサービスで本社の値より優先する環境変数を置き換える"
              onClick={() => void run(async () => {
                await saveVaultOverrides(overrideCode.trim(), splitNames(overrideNames));
                return `${overrideCode.trim()} の上書きを保存しました`;
              })}
            >上書きを保存</button>
          </div>
        </>
      )}

      <h3>Vault を選択</h3>
      <select value={project} disabled={busy} aria-label="Vault" onChange={(event) => {
        setProject(event.target.value);
        setName(''); setValue(''); setEditingShared(null); setBindCode(''); setBindNames(''); setMessage(null);
      }}>
        <option value="">共有Vault</option>
        {status.projects.map((p) => <option key={p.id} value={p.id}>{p.name} ({p.id})</option>)}
      </select>
      <p className="muted">共有とプロジェクトの値は別々に保存します。サービスに紐付けた値だけを渡し、同名の場合はプロジェクト側を優先します。</p>
      <div className="config-row">
        <input placeholder="新しいプロジェクトID" value={projectId} onChange={(event) => setProjectId(event.target.value)} />
        <input placeholder="プロジェクト名" value={projectName} onChange={(event) => setProjectName(event.target.value)} />
        <button disabled={busy || !projectId.trim() || !projectName.trim()} onClick={() => void run(async () => {
          const id = projectId.trim();
          await saveVaultProject(id, projectName.trim());
          setProject(id); setProjectId(''); setProjectName(''); setName(''); setValue(''); setEditingShared(null); setBindNames('');
          return 'プロジェクトVaultを保存しました';
        })}>プロジェクトを保存</button>
      </div>

      <h3>値 — {project ? selected && 'name' in selected ? selected.name : project : '共有Vault'}</h3>
      <table className="config-table">
        <thead><tr><th>名前</th><th>公開範囲</th><th>値</th><th>使うサービス</th><th>更新</th><th /></tr></thead>
        <tbody>
          {(selected?.entries ?? []).map((entry) => (
            <tr key={entry.name}>
              <td><code>{entry.name}</code></td>
              <td>{entry.visibility === 'shared' ? '共有' : '機密'}</td>
              <td>{entry.visibility === 'shared' ? <code>{sharedValues.get(entry.name)}</code> : '—'}</td>
              <td>{entry.used_by.join(', ') || '—'}</td>
              <td>{new Date(entry.updated_at).toLocaleString()}</td>
              <td>
                {entry.visibility === 'shared' && sharedValues.has(entry.name) && (
                  <button
                    disabled={busy}
                    title="この値を下の入力欄に読み込んで編集する"
                    onClick={() => { setName(entry.name); setValue(sharedValues.get(entry.name) ?? ''); setEditingShared(entry.name); setMessage(null); }}
                  >編集</button>
                )}
                <button disabled={busy} onClick={() => void run(async () => {
                  const visibility = entry.visibility === 'shared' ? 'secret' : 'shared';
                  await saveVaultVisibility(entry.name, visibility, project || undefined);
                  if (editingShared === entry.name) { setValue(''); setEditingShared(null); }
                  return visibility === 'shared' ? `${entry.name} を共有しました` : `${entry.name} を機密に戻しました`;
                })}>{entry.visibility === 'shared' ? '共有を解除' : 'AI に共有'}</button>
                <button
                  disabled={busy}
                  title="この値を削除する (紐付けは残り、未登録として表示される)"
                  onClick={() => void run(async () => { await deleteVaultEntry(entry.name, project || undefined); return `${entry.name} を削除しました`; })}
                >削除</button>
              </td>
            </tr>
          ))}
        </tbody>
      </table>
      <div className="config-row">
        <input placeholder="DATABASE_URL" value={name} onChange={(event) => {
          setName(event.target.value);
          if (editingShared !== null) { setValue(''); setEditingShared(null); }
        }} title="環境変数名 (英数字と _)" />
        <input
          type={sharedEdit ? 'text' : 'password'}
          placeholder={sharedEdit ? '共有値' : '機密値'}
          value={value}
          onChange={(event) => setValue(event.target.value)}
          autoComplete="off"
        />
        <button
          className="primary"
          disabled={busy || !name.trim()}
          onClick={() => void run(async () => {
            const save = sharedEdit ? saveSharedVaultEntry : saveVaultEntry;
            await save(name.trim(), value, project || undefined);
            setValue(''); setEditingShared(null);
            return `${name.trim()} を保存しました`;
          })}
        >保存</button>
      </div>

      <h3>使用する環境変数 (サービスごと)</h3>
      <table className="config-table">
        <thead><tr><th>サービス</th><th>環境変数</th></tr></thead>
        <tbody>
          {Object.entries(selected?.bindings ?? {}).map(([code, names]) => (
            <tr key={code}>
              <td><code>{code}</code></td>
              <td>{names.map((entry) => (
                <span key={entry.name} className={entry.present ? '' : 'error'} title={entry.present ? '登録済み' : '値が未登録 (このままだと起動を止める)'}>
                  {entry.name}{entry.present ? '' : ' (未登録)'}{' '}
                </span>
              ))}</td>
            </tr>
          ))}
        </tbody>
      </table>
      <div className="config-row">
        <input placeholder="サービスコード" value={bindCode} onChange={(event) => setBindCode(event.target.value)} />
        <input placeholder="DATABASE_URL, API_KEY" value={bindNames} onChange={(event) => setBindNames(event.target.value)} title="空にして保存すると紐付けを外す" />
        <button
          disabled={busy || !bindCode.trim()}
          title="このサービスが起動時に受け取る環境変数を置き換える"
          onClick={() => void run(async () => {
            await saveVaultBindings(bindCode.trim(), splitNames(bindNames), project || undefined);
            return `${bindCode.trim()} の紐付けを保存しました`;
          })}
        >紐付けを保存</button>
      </div>

      {message && <p className={message.ok ? 'ok' : 'error'}>{message.text}</p>}
    </section>
  );
}
