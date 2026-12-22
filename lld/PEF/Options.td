//===- Options.td ---------------------------------------------------------===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

include "CommonOptions.td"

def e : JoinedOrSeparate<["-"], "e">, MetaVarName<"<symbol>">,
        HelpText<"The function where the program starts (main)">;
def entry : Separate<["--"], "entry">, Alias<e>;
def entry_eq : Joined<["--"], "entry=">, Alias<e>;
defm imports : Eq<"imports", "<file>",
    "The import index: a JSON file with what the shared libraries export "
    "(default: imports.json in a -L directory)">;
defm pef : Eq<"pef", "<file>", "Write the bare PEF container here">;
def carbon : F<"carbon">, HelpText<"Import from CarbonLib before others">;
