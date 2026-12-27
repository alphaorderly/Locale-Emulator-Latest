using System;

namespace LECommonLibrary;

public static class ProfileResolver
{
    public static LEProfile ResolveDefault(string applicationPath)
    {
        var own = LEConfig.GetProfiles(applicationPath + ".le.config");
        if (own.Length != 0) return own[0];
        var global = LEConfig.GetProfiles();
        return global.Length != 0 ? global[0] : new LEProfile(true);
    }
}
