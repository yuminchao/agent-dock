/** 按已验证能力分级。Args: 开关、开场、逐轮上下文及接收证据。Returns: 投递模式。Raises: 无。 */
export function mode(enabled, opening, pre, receipt) {
  if (!enabled) return 'off';
  if (!pre) return opening ? 'opening' : 'unverified';
  return receipt ? 'confirmed' : 'pending';
}
