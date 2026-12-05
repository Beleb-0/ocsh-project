## Contributors

## Contributors

<table>
  <tr>
    <th>Membre</th>
    <th>GitHub</th>
  </tr>
  <tr>
    <td>ROUMANI Ziad</td>
    <td>
      <a href="https://github.com/zmimra">
        <img src="https://github.com/zmimra.png" width="40" align="middle">
        zmimra
      </a>
    </td>
  </tr>
  <tr>
    <td>LOUKID Youssef</td>
    <td>
      <a href="https://github.com/Beleb-0">
        <img src="https://github.com/Beleb-0.png" width="40" align="middle">
        Beleb-0
      </a>
    </td>
  </tr>
  <tr>
    <td>OUAHSSI Anir</td>
    <td>
      <a href="https://github.com/anirouahssi">
        <img src="https://github.com/anirouahssi.png" width="40" align="middle">
        anirouahssi
      </a>
    </td>
  </tr>
  <tr>
    <td>MEHDAOUI Zaid</td>
    <td>
      <a href="https://github.com/zaidmehdaoui123-bit">
        <img src="https://github.com/zaidmehdaoui123-bit.png" width="40" align="middle">
        zaidmehdaoui123-bit
      </a>
    </td>
  </tr>
</table>

  ------------------------------------------------------------------------------

# OCSH — Mini-shell Unix en C

Projet du cours **Systèmes d'Exploitation — UIR / ESIN**
· Groupe : ZYAZ

OCSH est un petit interpréteur de commandes écrit en C, construit directement
sur les appels système POSIX (`fork`, `execvp`, `waitpid`, `pipe`, `dup2`, `signal`),

## Ce que fait OCSH

- **Commandes internes** : `go`, `path`, `say`, `past`, `export`, `info`, `osinfo`, `quit`
- **Alias** : `list` `show` `copy` `move` `del` `newdir` `newfile`
- **Variables** : `X=5`, `$X`, `$?`, `$!`
- **Redirections** : `>`  `>>`  `<`
- **Pipe** : `cmd1 -> cmd2`
- **Arrière-plan** : `cmd &`
- **Scripts** : `if`, `while`, `for`, `#` commentaires

## Exemples

```
ocsh> say Bonjour
ocsh> X=5
ocsh> say $X
ocsh> list -> grep c
ocsh> sleep 3 &
ocsh> for i in 1 2 3 ; do say $i ; done
```

Exécuter un script : `./ocsh tests/test_script.ocsh`
