import { spawn } from 'node:child_process'
import { join } from 'node:path'

/**
 * 在当前终端运行恢复进程，并将其退出状态交还启动器。
 * Args:
 *   executable: Node 可执行文件的绝对路径。
 *   args: 独立参数数组，不经过 shell 解释。
 * Returns:
 *   永不正常返回；子进程结束后以对应状态退出。
 * Raises:
 *   子进程无法启动时拒绝，让调用者报告终端释放后的错误。
 */
export async function spawnResumeProcess(executable: string, args: string[]): Promise<never> {
  return await new Promise<never>((_resolve, reject) => {
    const child = spawn(executable, args, { stdio: 'inherit', env: process.env, cwd: process.cwd(), shell: false })
    // Windows 控制台会向共享终端的父子进程同时广播 Ctrl-C。
    // 父进程保持存活，等待拥有终端的子进程自行清理并退出。
    const onInterrupt = (): void => {}
    let terminating = false
    const onTerminate = (): void => {
      if (terminating || child.pid === undefined) return
      if (process.platform !== 'win32') { child.kill('SIGTERM'); return }
      terminating = true
      // 仅结束本次创建的子进程及其后代；等待系统清理完成，不能由中间进程 exit 提前退出。
      const killer = spawn(join(process.env.SystemRoot!, 'System32', 'taskkill.exe'),
        ['/PID', String(child.pid), '/T', '/F'], { shell: false, stdio: 'ignore' })
      killer.once('error', (error) => {
        cleanup()
        process.stderr.write(`dsh: resume process-tree termination failed: ${String(error)}\n`)
        process.exit(1)
      })
      killer.once('close', (code) => {
        cleanup()
        if (code !== 0) process.stderr.write(`dsh: taskkill failed with exit code ${String(code)}\n`)
        process.exit(code === 0 ? 143 : 1)
      })
    }
    process.on('SIGINT', onInterrupt)
    process.on('SIGTERM', onTerminate)
    const cleanup = (): void => {
      process.off('SIGINT', onInterrupt)
      process.off('SIGTERM', onTerminate)
    }
    child.once('error', (error) => { cleanup(); reject(error) })
    child.once('exit', (code, signal) => {
      if (terminating) return
      cleanup()
      process.exit(code ?? (signal === 'SIGINT' ? 130 : signal === 'SIGTERM' ? 143 : 1))
    })
  })
}
