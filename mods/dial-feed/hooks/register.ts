import type { Engine, Register, SessionRateLimit } from 'claude-code'

// 小圆表的桥接程序读这个文件；格式和状态栏版本一致：
// { at, source, rate_limits: { five_hour: { used_percentage, resets_at(秒) }, ... } }
const save = async ($: Engine, limits: SessionRateLimit[]) => {
  if (!limits.length) return
  const home = await $.env.get("HOME")
  if (!home) return
  const rate_limits: Record<string, { used_percentage: number; resets_at?: number }> = {}
  for (const l of limits) {
    const reset = l.resetsAt ? Math.round(Date.parse(l.resetsAt) / 1000) : undefined
    rate_limits[l.kind] = { used_percentage: l.percentUsed, ...(Number.isFinite(reset) ? { resets_at: reset } : {}) }
  }
  const body = JSON.stringify({ at: (await $.clock.now()) / 1000, source: "mod", rate_limits })
  await $.fs.write(`${home}/.claude/rate-limits.json`, body + "\n")
}

// 唱片转不转、Clawd 动不动：每个会话一份 ~/.claude/dial/<会话 id>.json，{ running, msg, at }。
// 只看主线（agentId 为空），子代理的开始结束不算。
const mark = async ($: Engine, running: boolean, msg: string) => {
  const home = await $.env.get("HOME")
  if (!home) return
  const body = JSON.stringify({ running, msg, at: (await $.clock.now()) / 1000 })
  await $.fs.write(`${home}/.claude/dial/${await $.session.id()}.json`, body + "\n")
}

export const register: Register = (on) => {
  on("turn.start", async ($, e, next) => {
    if (e.agentId === undefined) try { await mark($, true, "thinking") } catch {}
    return next(e)
  })
  // 一轮里每次向模型发请求都报一次平安：窗口半路被关掉、来不及写「结束」时，桥接靠这个判断它早停了
  on("turn.step", async function* ($, e, next) {  // 流式事件：原样把模型的输出往下传
    if (e.agentId === undefined) try { await mark($, true, "thinking") } catch {}
    return yield* next(e)
  })
  on("tool.call", async ($, e, next) => {
    if (e.agentId === undefined) try { await mark($, true, `using ${e.tool}`) } catch {}
    return next(e)
  }).catch(($, e, next) => next(e))  // 出什么错都照常放行工具，表只是旁观
  on("turn.complete", async ($, e, next) => {
    const r = await next(e)
    if (e.agentId === undefined) try { await mark($, false, "") } catch {}
    return r
  })
  on("session.end", async ($, e, next) => {
    try { await mark($, false, "") } catch {}
    return next(e)
  })
  on("session.start", async ($, e, next) => {
    const r = await next(e)
    try { await save($, (await $.session.usage()).rateLimits) } catch {}
    return r
  })
  on("session.measure", async ($, e, next) => {
    if (e.changed.includes("rateLimits")) {
      try { await save($, e.rateLimits) } catch {}
    }
    return next(e)
  })
}
