# llfcchat Season_2 一键停止脚本

Write-Host "=== 停止所有服务 ==="

# 停止 C++ 服务
$procs = @("GateServer", "ChatServer", "ChatServer2", "StatusServer", "ResourceServer", "node")
foreach ($p in $procs) {
    $proc = Get-Process -Name $p -ErrorAction SilentlyContinue
    if ($proc) {
        $proc | Stop-Process -Force
        Write-Host "  停止 $p"
    }
}

# 停止 Docker
docker-compose down
Write-Host "  停止 Docker MySQL/Redis"

Write-Host ""
Write-Host "=== 所有服务已停止 ==="
