using NoHello.Controls;

namespace NoHello.Core
{
    internal static class Hints
    {
        public static (string text, ScanTone tone) Describe(string hint)
        {
            switch (hint)
            {
                case "ok": return ("Face found. Looking good.", ScanTone.Ok);
                case "noface": return ("No face in view. Sit where the camera can see you.", ScanTone.Brand);
                case "multiple": return ("More than one face. Only you should be in the frame.", ScanTone.Warn);
                case "tooclose": return ("A little too close. Lean back slightly.", ScanTone.Warn);
                case "toofar": return ("Move a little closer to the camera.", ScanTone.Warn);
                case "dark": return ("It's too dark. Add some light in front of you.", ScanTone.Warn);
                default: return (null, ScanTone.Brand);
            }
        }

        public static string EngineExit(int code, string error)
        {
            if (!string.IsNullOrEmpty(error)) return error;
            switch (code)
            {
                case 2: return "The camera couldn't be opened. Close other apps that might be using it (Teams, Zoom, the Camera app) and try again.";
                case 3: return "No face is enrolled yet. Enrol your face first.";
                case -1: return "The face engine couldn't be started.";
                default: return "The face engine stopped unexpectedly (code " + code + "). Details are in engine.log.";
            }
        }
    }
}
