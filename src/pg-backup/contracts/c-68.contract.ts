export default {
  post: (result: string[], options: { port: number; database: string; snapshot: string; excluded: readonly string[] }) =>
    result.includes('--format=custom')
    && result[result.indexOf('-h') + 1] === '127.0.0.1'
    && result[result.indexOf('-U') + 1] === 'backup_reader'
    && result[result.indexOf('-p') + 1] === String(options.port)
    && result.includes(`--snapshot=${options.snapshot}`)
    && options.excluded.every((table) => result.includes(`--exclude-table-data-and-children=*.${table}`))
    && !result.some((arg) => /password|postgres(ql)?:\/\//i.test(arg)),
};
