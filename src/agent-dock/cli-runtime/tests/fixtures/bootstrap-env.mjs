process.stdout.write(JSON.stringify({
  options: process.env.NODE_OPTIONS,
  config: JSON.parse(process.env.OPENCODE_CONFIG_CONTENT),
  capture: process.env.AGENT_DOCK_EVENT_PIPE ?? null,
  user: process.env.USER_OPTION
}));
