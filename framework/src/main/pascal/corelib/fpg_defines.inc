// common compiler options
{$mode objfpc}{$H+}
{$codepage utf8}
{$interfaces com}
{$if defined(darwin)}
  {$define AggCanvas}
  {$modeswitch objectivec1}
{$endif}
{$if defined(OHOS)}
  { OHOS supports both AGGCanvas (default, AggPas software rendering) and
    native_drawing (GPU-accelerated via Skia) paths.
    Define NO_AGGCANVAS to use the native OHOS_Drawing API instead. }
  {$define NO_AGGCANVAS}
  {$ifndef NO_GLPresenter}
  {$define GLPresenter}
  {$endif}
{$endif}

{ GLBackend is the Phase 2 TfpgGLCanvas backend.  It always includes the
  Phase 1 GL presenter so a mixed/fallback build keeps the same GL surface
  and first-frame handling. }
{$ifdef GLBackend}
  {$define GLPresenter}
{$endif}
{$WARN 5024 off : Parameter "$1" not used}


// The AggPas hybrid canvas is the default canvas on all platforms.
// Font rendering uses FreeType on Linux/FreeBSD/macOS (system library) and
// the Win32 GDI TrueType engine on Windows (no external DLL required).
{$ifndef NO_AGGCANVAS}
  {$define AggCanvas}
{$endif}


// **** Feature specific defines ****
{$ifdef WINDOWS}
  // enable or disable DND support. Disabled by default while implementing AlienWindows.
  {$define HAS_DND}
  // enable or disaple window opacity support
  {$define HAS_OPACITY}
{$endif}


// *************  DEBUG use only - [start]  *************
{.$define CStackDebug}      // call stack output
{.$define GDEBUG}           // various verbose output to console
{.$Define DNDDEBUG}         // drag-n-drop specific debugging
{.$Define DND_DEBUG}        // drag-n-drop specific debugging
{.$Define X11CanvasDEBUG}   // As the name suggests
{.$Define DEBUG_NETWMSTATE} // Debug _NET_WM_STATE property messages
{.$Define DEBUGKEYS}        // Debug key input - currently GDI testing
// *************  DEBUG use only - [end]    *************

// Check if we are specifically on the Development/Main branch (3.3.x)
{$IF FPC_FULLVERSION >= 30300}
	{$DEFINE FPC_IS_MAIN}
{$ENDIF}
