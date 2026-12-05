import { spawn } from 'node:child_process';

/** 执行无 shell 子进程并分别收集输出。
 * Args:
 *   executable: 受信任可执行文件路径。
 *   argv: 原样传递的参数数组。
 *   options: 工作目录、环境增量、取消信号、时限和输出上限。closeInputOnLine 在匹配输出行时关闭输入。
 * Returns: 进程退出码及独立标准输出和错误输出。
 * Raises: 启动失败、超时、取消或输出超限。
 */
export function runProcess(executable, argv, { cwd, env = {}, signal, timeoutMs = 10000, maxBytes = 1048576, input = '', closeInputOnLine } = {}) {
  return new Promise((resolve, reject) => {
    if (signal?.aborted) {
      reject(Object.assign(new Error('Cancelled'), { code: 'Cancelled' }));
      return;
    }
    const child = spawn(executable, argv, { shell: false, windowsHide: true, cwd, env: { ...process.env, ...env }, stdio: ['pipe', 'pipe', 'pipe'] });
    const stdout = [], stderr = [];
    let bytes = 0, failure, finished = false;
    const stop = code => {
      if (failure || finished) return;
      failure = Object.assign(new Error(code), { code });
      if (process.platform === 'win32' && child.pid) {
        const killer = spawn(`${process.env.SystemRoot}\\System32\\taskkill.exe`, ['/PID', String(child.pid), '/T', '/F'], { shell: false, windowsHide: true, stdio: 'ignore' });
        killer.on('error', () => child.kill());
      } else child.kill('SIGKILL');
    };
    const abort = () => stop('Cancelled');
    signal?.addEventListener('abort', abort, { once: true });
    const timer = setTimeout(() => stop('Timeout'), timeoutMs);
    const collect = target => data => {
      bytes += data.length;
      if (bytes > maxBytes) stop('OutputLimitExceeded');
      else target.push(data);
    };
    let lineBuffer = '';
    let inputClosed = !closeInputOnLine;
    child.stdout.on('data', data => {
      collect(stdout)(data);
      if (inputClosed || failure) return;
      lineBuffer += data.toString('utf8');
      const lines = lineBuffer.split('\n');
      lineBuffer = lines.pop();
      if (lines.some(closeInputOnLine)) {
        inputClosed = true;
        child.stdin.end();
      }
    });
    child.stderr.on('data', collect(stderr));
    child.stdin.on('error', () => {});
    child.on('error', error => { failure ??= error; });
    child.on('close', code => {
      finished = true;
      clearTimeout(timer);
      signal?.removeEventListener('abort', abort);
      if (failure) reject(failure);
      else resolve({ code, stdout: Buffer.concat(stdout).toString('utf8'), stderr: Buffer.concat(stderr).toString('utf8') });
    });
    if (closeInputOnLine) child.stdin.write(input);
    else child.stdin.end(input);
  });
}
