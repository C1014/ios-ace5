# iOS 27 on the OnePlus Ace 5

iOS 27.0 running directly on the **OnePlus Ace 5 with the Snapdragon 8 Gen 3** (PKG110), next to Android. A normal restart is always
Android; iOS starts from a computer, or from the phone's Recovery.

**An early alpha.** There is no finished image to download, and there cannot be: it would hold Apple's and OnePlus's files. You bring Apple's iOS
file, and the patcher fits it to your phone, on your computer. It has been tried on **one phone**. Not for the Ace 5 Pro, the Ace 5 Ultra, the OnePlus 13R or any other phone.

**Read [the guide](Documentation/giuliac-guide.md) first**, warnings included: what works, what does not, what you need, and how to take it off again.
Then one command does it, and asks before each thing it writes to the phone:

```sh
mkdir ace5 && cd ace5
git clone https://github.com/C1014/ios-ace5.git
ios-ace5/patcher.sh
```

- [What changed](CHANGELOG.md)
- **[Taking this port over](Documentation/giuliac-handover.md)**: its maker has left it to others; where it stands, what is missing, where to start
- [How it works on this phone](arch/arm64/boot/dts/giuliac/README.md)
- [All the documents](Documentation/README.md); many are about the project this one comes from

Nothing of Apple's, OnePlus's or Qualcomm's is in this repository. What you build holds their files and your phone's own identity: it is
for your own phone, and not to be passed on.

## Where it comes from

This is a port of [ios-hyper](https://github.com/melvincarroz/ios-hyper) by melvincarroz and its contributors, which runs iOS on the
Xiaomi 17 Pro Max ([its own text](README.ios-hyper.md)), built on Apple's open-source XNU kernel and many other projects:
[NOTICE.md](NOTICE.md) credits them all. Some files, options and identifiers still have that project's name. Please do not report the
Ace 5's problems there.

Not affiliated with or endorsed by Apple, OnePlus or Qualcomm.
