# SPDX-License-Identifier: GPL-2.0
# A WPF window: does WPF draw with the GPU here, through which driver, how fast?
#   powershell -NoProfile -ExecutionPolicy Bypass -File wpf.ps1 [-Seconds 10] [-Shot <png>] [-Umd <dll>]
# On the logged-on desktop. Tier 2 is WPF drawing through Direct3D 9; whether
# that is the GPU says the driver that is loaded: with WARP it is 2 as well.
# -Umd: with this user-mode driver instead of the installed one, in this process
# only (umdhook.dll next to this script); -Sim plays the kernel driver too.
# Exit code 0 when the window was drawn, whatever the tier.
param([int]$Seconds = 10, [string]$Shot = '', [string]$Umd = '', [switch]$Sim)
$ErrorActionPreference = 'Stop'
if ($Umd) {
  $dll = Join-Path $PSScriptRoot 'umdhook.dll'
  Add-Type -Namespace Mali -Name Hook -MemberDefinition @"
[DllImport(@"$dll", CharSet = CharSet.Unicode)] public static extern int HookUmd(string umd, int sim);
[DllImport(@"$dll")] public static extern int HookResult();
"@
  if (-not [Mali.Hook]::HookUmd((Resolve-Path $Umd).Path, [int][bool]$Sim)) { throw 'the driver could not be put in place' }
}
Add-Type -AssemblyName PresentationFramework, PresentationCore, WindowsBase
[xml]$x = @'
<Window xmlns="http://schemas.microsoft.com/winfx/2006/xaml/presentation" xmlns:x="http://schemas.microsoft.com/winfx/2006/xaml"
        Title="WPF" Width="640" Height="480" Topmost="True" WindowStartupLocation="CenterScreen">
  <Grid>
    <Grid.Background><LinearGradientBrush><GradientStop Color="#203040"/><GradientStop Offset="1" Color="#4060A0"/></LinearGradientBrush></Grid.Background>
    <Viewport3D>
      <Viewport3D.Camera><PerspectiveCamera Position="0,1.2,4" LookDirection="0,-0.3,-1" FieldOfView="50"/></Viewport3D.Camera>
      <ModelVisual3D><ModelVisual3D.Content><Model3DGroup>
        <DirectionalLight Color="White" Direction="-0.5,-0.7,-1"/><AmbientLight Color="#404040"/>
        <GeometryModel3D><GeometryModel3D.Geometry>
          <MeshGeometry3D Positions="-1,-1,0 1,-1,0 1,1,0 -1,1,0" TriangleIndices="0 1 2 0 2 3" TextureCoordinates="0,1 1,1 1,0 0,0"/>
        </GeometryModel3D.Geometry>
        <GeometryModel3D.Material><DiffuseMaterial><DiffuseMaterial.Brush>
          <RadialGradientBrush><GradientStop Color="Orange"/><GradientStop Offset="1" Color="DarkRed"/></RadialGradientBrush>
        </DiffuseMaterial.Brush></DiffuseMaterial></GeometryModel3D.Material>
        <GeometryModel3D.BackMaterial><DiffuseMaterial Brush="SeaGreen"/></GeometryModel3D.BackMaterial>
        <GeometryModel3D.Transform><RotateTransform3D><RotateTransform3D.Rotation>
          <AxisAngleRotation3D x:Name="turn" Axis="0,1,0"/>
        </RotateTransform3D.Rotation></RotateTransform3D></GeometryModel3D.Transform></GeometryModel3D>
      </Model3DGroup></ModelVisual3D.Content></ModelVisual3D>
    </Viewport3D>
    <Border CornerRadius="16" BorderBrush="White" BorderThickness="3" Background="#80000000" Padding="16" HorizontalAlignment="Left" VerticalAlignment="Top" Margin="20">
      <TextBlock x:Name="text" Foreground="White" FontSize="24">WPF</TextBlock>
    </Border>
  </Grid>
</Window>
'@
$w = [Windows.Markup.XamlReader]::Load((New-Object System.Xml.XmlNodeReader $x))
$turn = $w.FindName('turn')
$a = New-Object Windows.Media.Animation.DoubleAnimation 0, 360, ([Windows.Duration][TimeSpan]::FromSeconds(8))
$a.RepeatBehavior = [Windows.Media.Animation.RepeatBehavior]::Forever
$script:frames = 0
[Windows.Media.CompositionTarget]::add_Rendering({ $script:frames++ })
$w.Add_ContentRendered({
  $turn.BeginAnimation([Windows.Media.Media3D.AxisAngleRotation3D]::AngleProperty, $a)
  $script:frames = 0
  $script:clock = [Diagnostics.Stopwatch]::StartNew()
  $t = New-Object Windows.Threading.DispatcherTimer
  $t.Interval = [TimeSpan]::FromSeconds($Seconds)
  $t.Add_Tick({
    $this.Stop()
    $script:fps = $script:frames / $script:clock.Elapsed.TotalSeconds
    if ($Shot) {
      Add-Type -AssemblyName System.Drawing
      $p = $w.PointToScreen((New-Object Windows.Point 0, 0))
      $b = New-Object Drawing.Bitmap 620, 430
      $g = [Drawing.Graphics]::FromImage($b)
      $g.CopyFromScreen([int]$p.X, [int]$p.Y, 0, 0, $b.Size)
      $b.Save($Shot)
    }
    $w.Close()
  })
  $t.Start()
})
$tier = [Windows.Media.RenderCapability]::Tier -shr 16
$w.FindName('text').Text = "WPF, tier $tier"
$null = $w.ShowDialog()
$loaded = @((Get-Process -Id $PID).Modules | Where-Object { $_.ModuleName -match '^(maliumd|libgallium|new|d3d10warp|d3d9on12|d3d9)' } | ForEach-Object { $_.ModuleName }) -join ', '
'{0}: tier {1}, {2:N0} frames a second, loaded: {3}' -f $env:PROCESSOR_ARCHITECTURE, $tier, $script:fps, $loaded
if ($Umd) { exit [Mali.Hook]::HookResult() }
exit 0
