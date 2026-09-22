# llfcchat Season_2 一键启动脚本
# 按顺序启动：Docker -> VarifyServer -> StatusServer -> ResourceServer -> ChatServer -> GateServer

$ErrorActionPreference = "SilentlyContinue"
$root = "F:\llfchat\llfcchat"

Write-Host "=== [1/7] 清理端口残留 ==="
$ports = @(50051, 50052, 50053, 8080, 8090, 50055, 50056)
foreach ($port in $ports) {
    $conns = Get-NetTCPConnection -LocalPort $port -State Listen -ErrorAction SilentlyContinue
    if ($conns) {
        $conns | ForEach-Object { Stop-Process -Id $_.OwningProcess -Force }
        Write-Host "  清理端口 $port 上的残留进程"
    }
}

Write-Host "=== [2/7] 启动 Docker MySQL/Redis ==="
docker-compose up -d
Start-Sleep -Seconds 3

function Start-Service {
    param($name, $exePath, $workDir, $port)
    
    Write-Host "=== 启动 $name (端口 $port) ==="
    
    # 检查 exe 是否存在
    if (-not (Test-Path $exePath)) {
        Write-Host "  ❌ $name 启动失败: 找不到 $exePath"
        return $false
    }
    
    # 启动进程
    $proc = Start-Process $exePath -WorkingDirectory $workDir -WindowStyle Hidden -PassThru
    Start-Sleep -Seconds 2
    
    # 检查进程是否还活着
    if ($proc.HasExited) {
        Write-Host "  ❌ $name 启动失败: 进程已退出 (退出码: $($proc.ExitCode))"
        return $false
    }
    
    # 检查端口是否在监听
    $listening = Get-NetTCPConnection -LocalPort $port -State Listen -ErrorAction SilentlyContinue
    if (-not $listening) {
        Write-Host "  ⚠️  $name 进程运行中，但端口 $port 未监听"
        return $false
    }
    
    Write-Host "  ✅ $name 启动成功 (PID: $($proc.Id))"
    return $true
}

Write-Host "=== [3/7] 启动 VarifyServer (Node.js, 端口 50051) ==="
Start-Process powershell -ArgumentList "-NoExit", "-Command", "cd $root\server\VarifyServer; node server.js" -WindowStyle Hidden
Start-Sleep -Seconds 2
$v_ok = Get-NetTCPConnection -LocalPort 50051 -State Listen -ErrorAction SilentlyContinue
if ($v_ok) { Write-Host "  ✅ VarifyServer 启动成功" } else { Write-Host "  ❌ VarifyServer 启动失败" }

Start-Service -name "StatusServer" -exePath "$root\server\StatusServer\x64\Debug\StatusServer.exe" -workDir "$root\server\StatusServer\x64\Debug" -port 50052 | Out-Null

Start-Service -name "ResourceServer" -exePath "$root\server\ResourceServer\x64\Debug\ResourceServer.exe" -workDir "$root\server\ResourceServer\x64\Debug" -port 50053 | Out-Null

Start-Service -name "ChatServer" -exePath "$root\server\ChatServer\x64\Debug\ChatServer.exe" -workDir "$root\server\ChatServer\x64\Debug" -port 8090 | Out-Null

Start-Service -name "GateServer" -exePath "$root\server\GateServer\x64\Debug\GateServer.exe" -workDir "$root\server\GateServer\x64\Debug" -port 8080 | Out-Null

Write-Host ""
Write-Host "=== 服务状态汇总 ==="
$services = @(
    @{Name="VarifyServer"; Port=50051},
    @{Name="StatusServer"; Port=50052},
    @{Name="ResourceServer"; Port=50053},
    @{Name="ChatServer"; Port=8090},
    @{Name="GateServer"; Port=8080}
)
foreach ($s in $services) {
    $listening = Get-NetTCPConnection -LocalPort $s.Port -State Listen -ErrorAction SilentlyContinue
    if ($listening) {
        Write-Host "  ✅ $($s.Name)  端口 $($s.Port)"
    } else {
        Write-Host "  ❌ $($s.Name)  端口 $($s.Port) 未监听"
    }
}
Write-Host ""
Write-Host "日志目录: $root\logs\"

